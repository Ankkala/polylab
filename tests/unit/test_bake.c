/* test_bake: bakes small models built from source text and checks the baker (spec/bake.md):
 * determinism across row splits and threads, ownership (only the owner faces bake; a mirrored
 * half shares texels without baking them), tiling (the first repeat owns the tile, full coverage),
 * texture sampling and orientation, AO in a concave corner, lit brighter on the sun side, the
 * normal map's axes. Writes build/test_bake_*.png (upscaled, empty texels dark magenta) to look
 * at, and prints one hash of all baked bytes to compare between platforms.
 *
 *     test_bake                 the tests
 *     test_bake --perf          also time a 512 x 512 lit bake of a ~20k-triangle source
 *     test_bake --model F.plob  bake every bake of a model file into build/test_bake_<texture>.png
 */
#define _POSIX_C_SOURCE 200809L
#include "plob3d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#ifndef _WIN32
#include <pthread.h>
#include <sys/stat.h>
#define MKDIR(p) mkdir(p, 0755)
#else
#include <direct.h>
#define MKDIR(p) _mkdir(p)
#endif

static int failures;
#define CHECK(c)                                                                                                       \
    do {                                                                                                               \
        if (!(c)) {                                                                                                    \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #c);                                      \
            failures++;                                                                                                \
        }                                                                                                              \
    } while (0)

static uint64_t all_hash = 0xcbf29ce484222325ULL;

static uint64_t fnv(uint64_t h, const uint8_t *p, size_t n) {
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= p[i];
        h *= 0x100000001b3ULL;
    }
    return h;
}

static double now(void) {
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

/* ------------------------------------------------------------------ minimal PNG (stored deflate) */

static uint32_t crc_tab[256];

static uint32_t crc(uint32_t c, const uint8_t *p, size_t n) {
    size_t i;
    if (!crc_tab[1]) {
        uint32_t k, x;
        int j;
        for (k = 0; k < 256; k++) {
            x = k;
            for (j = 0; j < 8; j++) x = (x & 1) ? 0xEDB88320u ^ (x >> 1) : x >> 1;
            crc_tab[k] = x;
        }
    }
    c = ~c;
    for (i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static void put32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static void chunk(FILE *f, const char *type, const uint8_t *data, size_t n) {
    uint8_t hdr[8], tail[4];
    uint32_t c;
    put32(hdr, (uint32_t)n);
    memcpy(hdr + 4, type, 4);
    fwrite(hdr, 1, 8, f);
    if (n) fwrite(data, 1, n, f);
    c = crc(0, hdr + 4, 4);
    c = crc(c, data, n);
    put32(tail, c);
    fwrite(tail, 1, 4, f);
}

/* RGB PNG of an RGBA image scaled up by `s`; texels with alpha 0 drawn dark magenta. */
static void write_png(const char *path, const uint8_t *rgba, int w, int h, int s) {
    int W = w * s, H = h * s, x, y;
    size_t raw_n = (size_t)H * (size_t)(1 + 3 * W), nblocks = (raw_n + 65534) / 65535, zn = 2 + raw_n + 5 * nblocks + 4, i, o = 0;
    uint8_t *raw = (uint8_t *)malloc(raw_n), *z = (uint8_t *)malloc(zn), ihdr[13];
    uint32_t a = 1, bsum = 0;
    FILE *f;
    for (y = 0; y < H; y++) {
        uint8_t *row = raw + (size_t)y * (size_t)(1 + 3 * W);
        row[0] = 0;
        for (x = 0; x < W; x++) {
            const uint8_t *p = rgba + 4 * ((size_t)(y / s) * (size_t)w + (size_t)(x / s));
            row[1 + 3 * x] = p[3] ? p[0] : 64;
            row[2 + 3 * x] = p[3] ? p[1] : 0;
            row[3 + 3 * x] = p[3] ? p[2] : 64;
        }
    }
    z[o++] = 0x78;
    z[o++] = 0x01;
    for (i = 0; i < raw_n; i += 65535) {
        size_t n = raw_n - i < 65535 ? raw_n - i : 65535;
        z[o++] = (uint8_t)(i + n == raw_n);
        z[o++] = (uint8_t)n;
        z[o++] = (uint8_t)(n >> 8);
        z[o++] = (uint8_t)~n;
        z[o++] = (uint8_t)(~n >> 8);
        memcpy(z + o, raw + i, n);
        o += n;
    }
    for (i = 0; i < raw_n; i++) {
        a = (a + raw[i]) % 65521;
        bsum = (bsum + a) % 65521;
    }
    put32(z + o, (bsum << 16) | a);
    o += 4;
    f = fopen(path, "wb");
    if (f) {
        fwrite("\x89PNG\r\n\x1a\n", 1, 8, f);
        put32(ihdr, (uint32_t)W);
        put32(ihdr + 4, (uint32_t)H);
        ihdr[8] = 8;
        ihdr[9] = 2;
        ihdr[10] = ihdr[11] = ihdr[12] = 0;
        chunk(f, "IHDR", ihdr, 13);
        chunk(f, "IDAT", z, o);
        chunk(f, "IEND", NULL, 0);
        fclose(f);
    }
    free(raw);
    free(z);
}

/* ------------------------------------------------------------------ running and baking */

typedef struct model {
    plob_program *p;
    plob_result *r;
} model;

static model load_model_with(const char *name, const char *src, const plob_host *host) {
    model m;
    int i;
    m.p = plob_load(src, strlen(src), name);
    m.r = plob_run_with(m.p, PLOB_ALL_STEPS, host);
    if (!plob_result_ok(m.r)) {
        fprintf(stderr, "%s: the model doesn't run\n", name);
        for (i = 0; i < plob_result_diag_count(m.r); i++) {
            const plob_diag *d = plob_result_diag(m.r, i);
            fprintf(stderr, "  %d:%d [%s] %s\n", d->line, d->col, d->code, d->message);
        }
        failures++;
    }
    return m;
}

static model load_model(const char *name, const char *src) { return load_model_with(name, src, NULL); }

static void free_model(model *m) {
    plob_result_free(m->r);
    plob_program_free(m->p);
}

static int bake_index(const plob_result *r, const char *texture) {
    int i;
    for (i = 0; i < plob_result_bake_count(r); i++)
        if (!strcmp(plob_result_texture(r, plob_result_bake(r, i).texture).name, texture)) return i;
    return -1;
}

typedef struct image {
    int w, h;
    uint8_t *px;
} image;

/* Bake by texture name with plob_bake; record the bytes in the overall hash and write a PNG. */
static image bake(model *m, const char *texture, const char *png) {
    image im;
    char err[256], path[512];
    int i = bake_index(m->r, texture);
    plob_bake_info info;
    memset(&im, 0, sizeof im);
    CHECK(i >= 0);
    if (i < 0) return im;
    info = plob_result_bake(m->r, i);
    im.w = info.width;
    im.h = info.height;
    im.px = (uint8_t *)calloc((size_t)im.w * (size_t)im.h * 4, 1);
    if (plob_bake(m->r, i, im.px, err, sizeof err)) {
        fprintf(stderr, "bake '%s': %s\n", texture, err);
        failures++;
    }
    all_hash = fnv(all_hash, im.px, (size_t)im.w * (size_t)im.h * 4);
    if (png) {
        int s = 1;
        while (im.w * s < 384 && s < 16) s++;
        snprintf(path, sizeof path, "build/test_bake_%s.png", png);
        write_png(path, im.px, im.w, im.h, s);
    }
    return im;
}

static const uint8_t *texel(const image *im, int x, int y) { return im->px + 4 * ((size_t)y * (size_t)im->w + (size_t)x); }

/* The texel under UV (u, v) in 0..1. */
static const uint8_t *at_uv(const image *im, double u, double v) {
    int x = (int)(u * im->w), y = (int)(v * im->h);
    if (x >= im->w) x = im->w - 1;
    if (y >= im->h) y = im->h - 1;
    return texel(im, x, y);
}

/* Mean of channel ch over the texels with centers in the UV rectangle, alpha 255 only. */
static double mean_uv(const image *im, double u0, double v0, double u1, double v1, int ch) {
    double s = 0;
    int n = 0, x, y;
    for (y = 0; y < im->h; y++)
        for (x = 0; x < im->w; x++) {
            double u = (x + 0.5) / im->w, v = (y + 0.5) / im->h;
            const uint8_t *p = texel(im, x, y);
            if (u < u0 || u > u1 || v < v0 || v > v1 || p[3] != 255) continue;
            s += ch < 3 ? p[ch] : (p[0] + p[1] + p[2]) / 3.0;
            n++;
        }
    return n ? s / n : -1;
}

/* ------------------------------------------------------------------ row splits and threads */

typedef struct worker {
    plob_baker *b;
    int y0, y1, step;
} worker;

static void *work(void *arg) {
    worker *w = (worker *)arg;
    int y;
    for (y = w->y0; y < w->y1; y += w->step) plob_bake_rows(w->b, y, y + 1);
    return NULL;
}

/* mode 0: one row at a time; 1: uneven chunks; 2: rows in reverse order; 3: four threads taking
 * interleaved rows; 4: ranges past the edges and empty ranges. */
static uint8_t *bake_split(model *m, int i, int mode) {
    plob_bake_info info = plob_result_bake(m->r, i);
    uint8_t *out = (uint8_t *)calloc((size_t)info.width * (size_t)info.height * 4, 1);
    char err[256];
    plob_baker *b = plob_bake_begin(m->r, i, err, sizeof err);
    int y, h = info.height;
    CHECK(b != NULL);
    if (!b) return out;
    if (mode == 0) {
        for (y = 0; y < h; y++) plob_bake_rows(b, y, y + 1);
    } else if (mode == 1) {
        int step = 1;
        for (y = 0; y < h; y += step, step = step % 7 + 2) plob_bake_rows(b, y, y + step);
    } else if (mode == 2) {
        for (y = h - 1; y >= 0; y--) plob_bake_rows(b, y, y + 1);
    } else if (mode == 3) {
#ifndef _WIN32
        pthread_t th[4];
        worker wk[4];
        int t;
        for (t = 0; t < 4; t++) {
            wk[t].b = b;
            wk[t].y0 = t;
            wk[t].y1 = h;
            wk[t].step = 4;
            pthread_create(&th[t], NULL, work, &wk[t]);
        }
        for (t = 0; t < 4; t++) pthread_join(th[t], NULL);
#else
        plob_bake_rows(b, 0, h);
#endif
    } else {
        plob_bake_rows(b, -5, h / 3);
        plob_bake_rows(b, 7, 7);
        plob_bake_rows(b, h / 3, h + 10);
    }
    plob_bake_end(b, out);
    return out;
}

/* ------------------------------------------------------------------ models */

/* A 2 m cube (low, flat, one atlas rect per face) and its detail model: a raised red F on the
 * front, a blue ball on the top, a half-sunk blue bump on the front right. */
static const char *CUBE =
    "plob3d 0.1\n"
    "texture 'lit', size: [192, 128]\n"
    "texture 'albedo', size: [192, 128]\n"
    "texture 'ao', size: [192, 128]\n"
    "texture 'normal', size: [192, 128]\n"
    "material.define 'low', texture: 'lit'\n"
    "material.define 'red', color: [0.8, 0.1, 0.1]\n"
    "material.define 'blue', color: [0.1, 0.2, 0.8]\n"
    "material.define 'white', color: [0.8, 0.8, 0.8]\n"
    "let T = 1 / 3\n"
    "object 'low'\n"
    "add.cube size: [2, 2, 2], at: [0, 0, 1]\n"
    "material 'low'\n"
    "select.faces '+z'\nuv.fit rect: [0, 0, T, 0.5]\n"
    "select.faces '-y'\nuv.fit rect: [T, 0, 2 * T, 0.5]\n"
    "select.faces '+y'\nuv.fit rect: [2 * T, 0, 1, 0.5]\n"
    "select.faces '-x'\nuv.fit rect: [0, 0.5, T, 1]\n"
    "select.faces '+x'\nuv.fit rect: [T, 0.5, 2 * T, 1]\n"
    "select.faces '-z'\nuv.fit rect: [2 * T, 0.5, 1, 1]\n"
    "object 'high', export: false\n"
    "add.cube size: [2, 2, 2], at: [0, 0, 1], divisions: [8, 8, 8]\n"
    "material 'white'\n"
    "select.faces where: f => f.normal.y < -0.99 and (f.x > -0.5 and f.x < -0.25 and f.z > 0.25 and f.z < 1.75 or\n"
    "    f.z > 1.5 and f.z < 1.75 and f.x > -0.5 and f.x < 0.5 or f.z > 1 and f.z < 1.25 and f.x > -0.5 and f.x < 0.25), expect: 11\n"
    "extrude 0.06\n"
    "material 'red'\n"
    "add.uvSphere segments: 32, rings: 16, radius: 0.35, at: [0.3, 0.2, 2.35]\n"
    "material 'blue'\nsmooth\n"
    "add.uvSphere segments: 32, rings: 16, radius: 0.25, at: [0.6, -1, 0.6]\n"
    "material 'blue'\nsmooth\n"
    "object 'low'\n"
    "select.all\n"
    "bake 'lit', from: 'high', cage: 0.35, reach: 0.1, samples: 64\n"
    "bake 'albedo', from: 'high', map: 'albedo', cage: 0.35, reach: 0.1\n"
    "bake 'ao', from: 'high', map: 'ao', cage: 0.35, reach: 0.1, samples: 64, aoDistance: 0.6\n"
    "bake 'normal', from: 'high', map: 'normal', cage: 0.35, reach: 0.1\n";

/* A box split at x = 0: the right half is unwrapped, the left half mirrors its UVs. The detail
 * model is the same box, red on the left, blue on the right. */
static const char *MIRROR =
    "plob3d 0.1\n"
    "texture 'right', size: [64, 64]\n"
    "texture 'left', size: [64, 64]\n"
    "material.define 'shell', texture: 'right'\n"
    "material.define 'red', color: [0.9, 0.1, 0.1]\n"
    "material.define 'blue', color: [0.1, 0.1, 0.9]\n"
    "object 'low'\n"
    "add.cube size: [2, 1, 1], divisions: [2, 1, 1], at: [0, 0, 0.5]\n"
    "material 'shell'\n"
    "select.faces where: f => f.x > 0\nuv.unwrap margin: 2\n"
    "select.faces where: f => f.x < 0\nuv.mirror 'x'\n"
    "object 'high', from: 'low', export: false\n"
    "select.faces where: f => f.x < 0\nmaterial 'red'\n"
    "select.faces where: f => f.x > 0\nmaterial 'blue'\n"
    "object 'low'\n"
    "select.faces where: f => f.x > 0\n"
    "bake 'right', from: 'high', map: 'albedo', padding: 0\n"
    "select.faces where: f => f.x < 0\n"
    "bake 'left', from: 'high', map: 'albedo', padding: 0\n";

/* A 3 m x 1 m wall whose UVs repeat a 1 m tile three times (u = 0 .. 3). The detail wall's first
 * module (u 0 .. 1, x -1.5 .. -0.5) is green, the others gray. */
static const char *TILED =
    "plob3d 0.1\n"
    "texture 'wall', size: [32, 16]\n"
    "material.define 'wallmat', texture: 'wall'\n"
    "material.define 'green', color: [0.1, 0.8, 0.1]\n"
    "material.define 'gray', color: [0.5, 0.5, 0.5]\n"
    "object 'low'\n"
    "add.plane size: [3, 1], rotate: [90, 0, 0], at: [0, 0, 0.5]\n"
    "material 'wallmat'\n"
    "uv.fit rect: [0, 0, 3, 1]\n"
    "object 'high', from: 'low', export: false\n"
    "loopCut x: [-0.5, 0.5]\n"
    "select.faces where: f => f.x < -0.5, expect: 1\nmaterial 'green'\n"
    "select.faces where: f => f.x > -0.5, expect: 2\nmaterial 'gray'\n"
    "object 'low'\n"
    "select.all\n"
    "bake 'wall', from: 'high', map: 'albedo', padding: 0\n";

/* A floor and a back wall meeting in a concave corner at y = 1, baked onto themselves. */
static const char *CORNER =
    "plob3d 0.1\n"
    "texture 'ao', size: [32, 64]\n"
    "material.define 'm', texture: 'ao'\n"
    "add.plane size: [2, 2], at: [0, 0, 0]\n"
    "material 'm'\nuv.fit rect: [0, 0, 1, 0.5]\n"
    "add.plane size: [2, 2], rotate: [90, 0, 0], at: [0, 1, 1]\n"
    "material 'm'\nuv.fit rect: [0, 0.5, 1, 1]\n"
    "select.all\n"
    "bake 'ao', from: 'main', map: 'ao', floor: false, samples: 64, aoDistance: 1\n";

/* A 2 m plane over a smaller 1.6 m one 5 cm below: rays from the outer band miss, the nearest
 * point (within cage + reach = 0.15 m) covers most of it, the outermost texels shade the low
 * plane itself (magenta). */
static const char *FALLBACK =
    "plob3d 0.1\n"
    "texture 't', size: [64, 64]\n"
    "material.define 'lowm', color: [1, 0, 1], texture: 't'\n"
    "material.define 'green', color: [0.1, 0.8, 0.1]\n"
    "object 'low'\n"
    "add.plane size: [2, 2]\n"
    "material 'lowm'\nuv.fit rect: [0, 0, 1, 1]\n"
    "object 'high', export: false\n"
    "add.plane size: [1.6, 1.6], at: [0, 0, -0.05]\n"
    "material 'green'\n"
    "object 'low'\n"
    "select.all\n"
    "bake 't', from: 'high', map: 'albedo', cage: 0.1, reach: 0.05, padding: 0\n";

/* A plane with a file texture baked onto a copy of itself. */
static const char *TEXTURED =
    "plob3d 0.1\n"
    "texture 'pattern', file: 'pattern.png', size: [8, 8]\n"
    "texture 'out', size: [8, 8]\n"
    "material.define 'src', color: [1, 1, 1], texture: 'pattern'\n"
    "material.define 'dst', texture: 'out'\n"
    "object 'low'\n"
    "add.plane size: [1, 1]\n"
    "material 'dst'\nuv.fit rect: [0, 0, 1, 1]\n"
    "object 'high', from: 'low', export: false\n"
    "material 'src'\n"
    "object 'low'\n"
    "bake 'out', from: 'high', map: 'albedo', padding: 0, supersample: 1\n";

/* A PNG of RGBA8 pixels with uncompressed (stored) deflate blocks: enough to hand the library
 * real file bytes without an encoder. */
static uint32_t crc_png(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int b;
    for (i = 0; i < n; i++) {
        c ^= p[i];
        for (b = 0; b < 8; b++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static size_t put_chunk(uint8_t *o, const char *type, const uint8_t *d, uint32_t len) {
    uint32_t c;
    o[0] = (uint8_t)(len >> 24), o[1] = (uint8_t)(len >> 16), o[2] = (uint8_t)(len >> 8), o[3] = (uint8_t)len;
    memcpy(o + 4, type, 4);
    if (len) memcpy(o + 8, d, len);
    c = crc_png(o + 4, len + 4);
    o[8 + len] = (uint8_t)(c >> 24), o[9 + len] = (uint8_t)(c >> 16), o[10 + len] = (uint8_t)(c >> 8), o[11 + len] = (uint8_t)c;
    return 12 + len;
}

static uint8_t *png_stored(int w, int h, const uint8_t *rgba, size_t *size) {
    size_t raw_n = (size_t)h * (size_t)(1 + 4 * w), i, n = 0;
    uint8_t *raw = (uint8_t *)malloc(raw_n), *z = (uint8_t *)malloc(raw_n + 16), *o = (uint8_t *)malloc(raw_n + 128), ihdr[13];
    uint32_t a = 1, b = 0;
    int y;
    for (y = 0; y < h; y++) {
        raw[(size_t)y * (size_t)(1 + 4 * w)] = 0;
        memcpy(raw + (size_t)y * (size_t)(1 + 4 * w) + 1, rgba + (size_t)y * (size_t)w * 4, (size_t)w * 4);
    }
    for (i = 0; i < raw_n; i++) a = (a + raw[i]) % 65521, b = (b + a) % 65521;
    z[0] = 0x78, z[1] = 0x01, z[2] = 1; /* zlib header; one final stored block (raw_n < 65536) */
    z[3] = (uint8_t)raw_n, z[4] = (uint8_t)(raw_n >> 8), z[5] = (uint8_t)~raw_n, z[6] = (uint8_t)(~raw_n >> 8);
    memcpy(z + 7, raw, raw_n);
    z[7 + raw_n] = (uint8_t)(b >> 8), z[8 + raw_n] = (uint8_t)b, z[9 + raw_n] = (uint8_t)(a >> 8), z[10 + raw_n] = (uint8_t)a;
    memcpy(o, "\x89PNG\r\n\x1a\n", 8);
    n = 8;
    memset(ihdr, 0, sizeof ihdr);
    ihdr[3] = (uint8_t)w, ihdr[7] = (uint8_t)h, ihdr[8] = 8, ihdr[9] = 6;
    n += put_chunk(o + n, "IHDR", ihdr, 13);
    n += put_chunk(o + n, "IDAT", z, (uint32_t)(raw_n + 11));
    n += put_chunk(o + n, "IEND", NULL, 0);
    free(raw);
    free(z);
    *size = n;
    return o;
}

/* A host that serves one in-memory file, pattern.png, and counts what it is asked for. */
typedef struct pattern_host {
    int fetches, fail;
    uint8_t px[8 * 8 * 4];
    uint8_t *png;
    size_t size;
} pattern_host;

static int ph_resolve(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    (void)user;
    (void)from;
    if (strcmp(path, "pattern.png") != 0) {
        snprintf(err, errlen, "no file %s", path);
        return 1;
    }
    snprintf(id, idlen, "mem:%s", path);
    return 0;
}

static int ph_fetch(void *user, const char *id, plob_bytes *out, char *err, size_t errlen) {
    pattern_host *s = (pattern_host *)user;
    (void)id;
    s->fetches++;
    if (s->fail) {
        snprintf(err, errlen, "unreadable");
        return 1;
    }
    out->data = s->png;
    out->size = s->size;
    return 0;
}

static plob_host pattern_host_init(pattern_host *s) {
    plob_host h;
    int x, y;
    memset(s, 0, sizeof *s);
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++) {
            uint8_t *p = s->px + 4 * (y * 8 + x);
            p[0] = (uint8_t)(x * 32);
            p[1] = (uint8_t)(y * 32);
            p[2] = (uint8_t)(100 + x * y);
            p[3] = 255;
        }
    s->png = png_stored(8, 8, s->px, &s->size);
    memset(&h, 0, sizeof h);
    h.user = s;
    h.resolve = ph_resolve;
    h.fetch = ph_fetch;
    return h;
}

/* ------------------------------------------------------------------ tests */

static void test_cube(void) {
    model m = load_model("cube", CUBE);
    image lit = bake(&m, "lit", "cube_lit"), alb = bake(&m, "albedo", "cube_albedo");
    image ao = bake(&m, "ao", "cube_ao"), nrm = bake(&m, "normal", "cube_normal");
    const double T = 1.0 / 3;
    int mode, i, all255 = 1;
    /* determinism: every way of splitting the rows gives the same bytes */
    for (i = 0; i < 4; i++) {
        image *im = i == 0 ? &lit : i == 1 ? &alb : i == 2 ? &ao : &nrm;
        int bi = bake_index(m.r, i == 0 ? "lit" : i == 1 ? "albedo" : i == 2 ? "ao" : "normal");
        for (mode = 0; mode < 5; mode++) {
            uint8_t *o;
            if (i > 0 && mode != 3) continue; /* the lit bake gets every mode, the others threads */
            o = bake_split(&m, bi, mode);
            if (memcmp(o, im->px, (size_t)im->w * (size_t)im->h * 4) != 0) {
                fprintf(stderr, "map %d: row split mode %d gives different bytes\n", i, mode);
                failures++;
            }
            free(o);
        }
    }
    /* every texel is owned (the six rects tile the atlas) */
    for (i = 0; i < lit.w * lit.h; i++)
        if (lit.px[4 * i + 3] != 255) all255 = 0;
    CHECK(all255);
    /* lit: the sun (default toward -x -y +z) lights -y, -x and +z; +y and +x are in shade */
    {
        /* plain white areas of each face: away from the F, the bump, the ball and the floor */
        double top = mean_uv(&lit, 0.02, 0.27, 0.12, 0.45, 3), front = mean_uv(&lit, T + 0.01, 0.02, T + 0.08, 0.3, 3);
        double back = mean_uv(&lit, 2 * T + 0.01, 0.02, 2 * T + 0.08, 0.3, 3), left = mean_uv(&lit, 0.01, 0.52, 0.08, 0.8, 3);
        double right = mean_uv(&lit, T + 0.01, 0.52, T + 0.08, 0.8, 3), bottom = mean_uv(&lit, 2 * T, 0.5, 1, 1, 3);
        printf("  lit means: top %.1f front %.1f back %.1f left %.1f right %.1f bottom %.1f\n", top, front, back, left, right,
               bottom);
        CHECK(front > back + 40);
        CHECK(left > right + 40);
        CHECK(top > back + 40);
        CHECK(bottom < 40);
    }
    /* albedo: white face, the red F (vertical bar at u_local ~0.31), the blue bump */
    {
        const uint8_t *white = at_uv(&alb, T + T * 0.1, 0.5 * 0.1), *bar = at_uv(&alb, T + T * 0.31, 0.5 * 0.5);
        const uint8_t *bump = at_uv(&alb, T + T * 0.8, 0.5 * 0.7);
        CHECK(white[0] > 220 && white[1] > 220 && white[2] > 220);
        CHECK(bar[0] > 200 && bar[1] < 120 && bar[2] < 120);
        CHECK(bump[2] > 200 && bump[0] < 120);
        /* the top under the ball: the bake ray starts inside the ball (cage 0.35), passes its
         * back faces and finds the cube's top, not the ball */
        CHECK(at_uv(&alb, 0.65 * T, 0.5 * 0.4)[0] > 220 && at_uv(&alb, 0.65 * T, 0.5 * 0.4)[2] > 220);
        /* the F reads upright and unmirrored: its top bar (z 1.5 .. 1.75, v_local 0.125 .. 0.25)
         * reaches right to u_local 0.75; its bottom (v_local 0.85) only has the bar on the left */
        CHECK(at_uv(&alb, T + T * 0.7, 0.5 * 0.19)[1] < 120);
        CHECK(at_uv(&alb, T + T * 0.7, 0.5 * 0.85)[1] > 200);
        CHECK(at_uv(&alb, T + T * 0.31, 0.5 * 0.85)[1] < 120);
    }
    /* ao: the bottom sits on the floor (black); the top is open except under the ball */
    {
        double top = mean_uv(&ao, 0, 0, T, 0.5, 0), bottom = mean_uv(&ao, 2 * T, 0.5, 1, 1, 0);
        printf("  ao means: top %.1f bottom %.1f\n", top, bottom);
        CHECK(bottom < 10);
        CHECK(top > 150);
    }
    /* normal map (OpenGL convention: R = +u, G = up in the image): the bump's left side leans
     * toward -u, its right side toward +u, its upper side up, its lower side down; the flat face
     * is (128, 128, 255) */
    {
        const uint8_t *l = at_uv(&nrm, T + T * 0.7, 0.5 * 0.7), *r = at_uv(&nrm, T + T * 0.9, 0.5 * 0.7);
        const uint8_t *u = at_uv(&nrm, T + T * 0.8, 0.5 * 0.6), *d = at_uv(&nrm, T + T * 0.8, 0.5 * 0.8);
        const uint8_t *flat = at_uv(&nrm, T + T * 0.1, 0.5 * 0.1);
        printf("  normal: left %d %d %d  right %d %d %d  up %d %d %d  down %d %d %d  flat %d %d %d\n", l[0], l[1], l[2], r[0], r[1],
               r[2], u[0], u[1], u[2], d[0], d[1], d[2], flat[0], flat[1], flat[2]);
        CHECK(l[0] < 90 && r[0] > 166);
        CHECK(u[1] > 166 && d[1] < 90);
        CHECK(flat[0] == 128 && flat[1] == 128 && flat[2] == 255);
    }
    free(lit.px);
    free(alb.px);
    free(ao.px);
    free(nrm.px);
    free_model(&m);
}

static void test_mirror(void) {
    model m = load_model("mirror", MIRROR);
    image r = bake(&m, "right", "mirror_right"), l = bake(&m, "left", "mirror_left");
    int i, n = 0, bad_r = 0, bad_l = 0, mask = 0;
    for (i = 0; i < r.w * r.h; i++) {
        const uint8_t *p = r.px + 4 * i, *q = l.px + 4 * i;
        if (p[3] != q[3]) mask++;
        if (!p[3]) continue;
        n++;
        if (!(p[2] > 200 && p[0] < 120)) bad_r++; /* the right half's owners see only blue */
        if (!(q[0] > 200 && q[2] < 120)) bad_l++; /* the left half's only red */
    }
    printf("  mirror: %d texels, %d not blue, %d not red, %d coverage differences\n", n, bad_r, bad_l, mask);
    CHECK(n > 1000);
    CHECK(bad_r == 0 && bad_l == 0 && mask == 0);
    free(r.px);
    free(l.px);
    free_model(&m);
}

static void test_tiled(void) {
    model m = load_model("tiled", TILED);
    image t = bake(&m, "wall", "tiled");
    int i, owned = 0, green = 0;
    for (i = 0; i < t.w * t.h; i++) {
        const uint8_t *p = t.px + 4 * i;
        owned += p[3] == 255;
        green += p[1] > 200 && p[0] < 120;
    }
    printf("  tiled: %d of %d texels owned, %d green\n", owned, t.w * t.h, green);
    CHECK(owned == t.w * t.h); /* padding 0: the repeats cover every texel */
    CHECK(green == t.w * t.h); /* the first repeat owns them all */
    free(t.px);
    free_model(&m);
}

static void test_corner(void) {
    model m = load_model("corner", CORNER);
    image a = bake(&m, "ao", "corner_ao");
    /* floor: v 0 .. 0.5, the corner at v = 0; wall: v 0.5 .. 1, the corner at v = 1 */
    double floor_near = mean_uv(&a, 0.25, 0, 0.75, 0.04, 0), floor_far = mean_uv(&a, 0.25, 0.38, 0.75, 0.45, 0);
    double wall_near = mean_uv(&a, 0.25, 0.96, 0.75, 1, 0), wall_far = mean_uv(&a, 0.25, 0.55, 0.75, 0.62, 0);
    printf("  corner ao: floor near %.1f far %.1f, wall near %.1f far %.1f\n", floor_near, floor_far, wall_near, wall_far);
    CHECK(floor_near < floor_far - 60);
    CHECK(wall_near < wall_far - 60);
    CHECK(floor_far > 240 && wall_far > 240);
    free(a.px);
    free_model(&m);
}

static void test_fallback(void) {
    model m = load_model("fallback", FALLBACK);
    image t = bake(&m, "t", "fallback");
    int x, y = 32, ok = 1;
    /* texel centers x = -1 + (col + 0.5) / 32: the high covers |x| <= 0.8 (cols 6 .. 57); the
     * nearest point reaches |x| <= 0.8 + sqrt(0.15^2 - 0.05^2) = 0.941 (cols 2 .. 61) */
    for (x = 0; x < 64; x++) {
        const uint8_t *p = texel(&t, x, y);
        int green = p[1] > 200 && p[0] < 120, magenta = p[0] > 240 && p[2] > 240 && p[1] < 20;
        if ((x >= 2 && x <= 61) ? !green : !magenta) {
            fprintf(stderr, "fallback: texel (%d, %d) = %d %d %d\n", x, y, p[0], p[1], p[2]);
            ok = 0;
        }
    }
    CHECK(ok);
    free(t.px);
    free_model(&m);
}

static void test_textured(void) {
    pattern_host st;
    plob_host host = pattern_host_init(&st);
    model m = load_model_with("textured", TEXTURED, &host);
    image t;
    int x, y, same = 1;
    t = bake(&m, "out", "textured");
    CHECK(st.fetches == 1); /* fetched through the host and decoded by the library */
    /* texel centers land on pattern texel centers: the sRGB round trip returns the bytes */
    for (y = 0; y < 8; y++)
        for (x = 0; x < 8; x++)
            if (memcmp(texel(&t, x, y), st.px + 4 * (y * 8 + x), 4) != 0) same = 0;
    CHECK(same);
    free(t.px);
    free_model(&m);
    {
        char err[256];
        uint8_t buf[8 * 8 * 4];
        model u = load_model("textured_no_host", TEXTURED); /* no host: file textures aren't applied */
        CHECK(plob_bake(u.r, 0, buf, err, sizeof err) == 0);
        CHECK(buf[0] == buf[4 * 7] && buf[0] > 200); /* plain white (1, 1, 1) */
        free_model(&u);
        st.fail = 1; /* a host that can't provide the file makes the bake fail */
        u = load_model_with("textured_failing_host", TEXTURED, &host);
        CHECK(plob_bake(u.r, 0, buf, err, sizeof err) != 0 && strstr(err, "pattern") != NULL);
        CHECK(plob_bake(u.r, 5, buf, err, sizeof err) != 0); /* no such bake */
        free_model(&u);
    }
    free(st.png);
}

/* ------------------------------------------------------------------ performance and models */

static const char *PERF =
    "plob3d 0.1\n"
    "texture 'big', size: [512, 512]\n"
    "material.define 'shell', texture: 'big'\n"
    "material.define 'paint', color: [0.7, 0.15, 0.1]\n"
    "material.define 'trim', color: [0.75, 0.75, 0.7]\n"
    "material.define 'dark', color: [0.08, 0.08, 0.1]\n"
    "object 'low'\n"
    "let T = 1 / 3\n"
    "add.cube size: [3, 2, 1.4], at: [0, 0, 0.7]\n"
    "material 'shell'\n"
    "select.faces '+z'\nuv.fit rect: [0, 0, 0.5, T]\n"
    "select.faces '-z'\nuv.fit rect: [0.5, 0, 1, T]\n"
    "select.faces '-y'\nuv.fit rect: [0, T, 0.5, 2 * T]\n"
    "select.faces '+y'\nuv.fit rect: [0.5, T, 1, 2 * T]\n"
    "select.faces '-x'\nuv.fit rect: [0, 2 * T, 0.5, 1]\n"
    "select.faces '+x'\nuv.fit rect: [0.5, 2 * T, 1, 1]\n"
    "object 'high', export: false\n"
    "add.cube size: [3, 2, 1.4], at: [0, 0, 0.7], divisions: [6, 4, 3]\n"
    "material 'paint'\n"
    "inset 0.06, individual: true, depth: -0.03\n"
    "material 'trim'\n"
    "select.all\n"
    "smooth\n"
    "subsurf 2\n"
    "add.uvSphere segments: 48, rings: 24, radius: 0.35, at: [0.8, 0, 1.6]\n"
    "material 'dark'\nsmooth\n"
    "add.uvSphere segments: 48, rings: 24, radius: 0.3, at: [-0.9, -1, 0.5]\n"
    "material 'trim'\nsmooth\n"
    "object 'low'\n"
    "select.all\n"
    "bake 'big', from: 'high', cage: 0.4, reach: 0.3, samples: 64, supersample: 2\n";

static void test_perf(void) {
    model m = load_model("perf", PERF);
    plob_tris t;
    double t0, t1;
    image im;
    int k;
    for (k = 0; k < plob_result_object_count(m.r); k++)
        if (!strcmp(plob_result_object(m.r, k).name, "high")) {
            plob_result_object_tris(m.r, k, &t);
            printf("  perf: source has %d triangles\n", t.ntris);
        }
    t0 = now();
    im = bake(&m, "big", "perf_lit");
    t1 = now();
    printf("  perf: 512 x 512 lit, 64 samples, supersample 2: %.2f s on one thread\n", t1 - t0);
    free(im.px);
    free_model(&m);
}

static void bake_file(const char *path) {
    FILE *f = fopen(path, "rb");
    char *src;
    long n;
    model m;
    int i;
    if (!f) {
        fprintf(stderr, "can't open %s\n", path);
        failures++;
        return;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    src = (char *)malloc((size_t)n + 1);
    n = (long)fread(src, 1, (size_t)n, f);
    src[n] = 0;
    fclose(f);
    m = load_model(path, src);
    for (i = 0; i < plob_result_bake_count(m.r); i++) {
        plob_bake_info info = plob_result_bake(m.r, i);
        const char *name = plob_result_texture(m.r, info.texture).name;
        double t0 = now(), t1;
        image im = bake(&m, name, name);
        t1 = now();
        printf("  %s: bake %d '%s' (%s, %d x %d) %.2f s\n", path, i, name, info.map, info.width, info.height, t1 - t0);
        free(im.px);
    }
    free_model(&m);
    free(src);
}

int main(int argc, char **argv) {
    int i, perf = 0;
    MKDIR("build");
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--perf")) perf = 1;
        else if (!strcmp(argv[i], "--model") && i + 1 < argc) {
            bake_file(argv[++i]);
            printf("test_bake: %s\n", failures ? "FAILED" : "ok");
            return failures ? 1 : 0;
        }
    }
    test_cube();
    test_mirror();
    test_tiled();
    test_corner();
    test_fallback();
    test_textured();
    printf("test_bake: hash of all baked bytes %016llx\n", (unsigned long long)all_hash);
    if (perf) test_perf();
    printf("test_bake: %s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
    return failures ? 1 : 0;
}
