/* plob mat: material files (spec/materials.md).
 *
 *   plob mat check FILE...        diagnostics, the tile and reference grid, parameters, channels
 *   plob mat export FILE [opts]   evaluate and write each channel as a PNG
 *   plob mat hash FILE...         FNV-1a 64 of the binary32 values of every output channel at the
 *                                 reference grid (the conformance hash)
 *   plob mat render FILE [opts]   a contact sheet of the material on a cube, a sphere, tiles, under
 *                                 raking light, on a floor to the horizon, and its maps (matview.c)
 *
 * Evaluation spreads each stage's rows over threads (pthreads; one thread on Windows); the values
 * don't depend on the split. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif
#include "plob_tools.h"

#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

double mat_seconds(void) {
#if defined(_WIN32)
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
#endif
}

plob_mat *mat_load_file(const char *path, int print_diags) {
    size_t len;
    char *src = read_file(path, &len);
    plob_mat *m;
    int i;
    if (!src) {
        fprintf(stderr, "plob: can't read %s\n", path);
        return NULL;
    }
    m = plob_mat_load(src, len, path);
    free(src);
    if (print_diags)
        for (i = 0; i < plob_mat_diag_count(m); i++) {
            const plob_diag *d = plob_mat_diag(m, i);
            fprintf(stderr, "%s:%d:%d: %s [%s] %s\n", path, d->line, d->col,
                    d->severity == PLOB_ERROR ? "error" : d->severity == PLOB_WARNING ? "warning" : "info", d->code, d->message);
        }
    return m;
}

/* ------------------------------------------------------------------ threads */

typedef struct mjob {
    plob_mat_eval *e;
    int stage, h, chunk, next;
#if !defined(_WIN32)
    pthread_mutex_t lock;
#endif
} mjob;

static void *mworker(void *arg) {
    mjob *j = (mjob *)arg;
    for (;;) {
        int y0;
#if !defined(_WIN32)
        pthread_mutex_lock(&j->lock);
#endif
        y0 = j->next;
        j->next += j->chunk;
#if !defined(_WIN32)
        pthread_mutex_unlock(&j->lock);
#endif
        if (y0 >= j->h) return NULL;
        plob_mat_rows(j->e, j->stage, y0, y0 + j->chunk);
    }
}

int mat_cpus(void) {
#if defined(_WIN32)
    return 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

/* All stages, rows over nthreads. */
void mat_eval_threads(plob_mat_eval *e, int h, int nthreads) {
    int s;
    for (s = 0; s < plob_mat_stage_count(e); s++) {
        mjob j;
        plob_mat_stage_begin(e, s);
        memset(&j, 0, sizeof j);
        j.e = e;
        j.stage = s;
        j.h = h;
        j.chunk = h / (nthreads * 4);
        if (j.chunk < 1) j.chunk = 1;
#if defined(_WIN32)
        (void)nthreads;
        mworker(&j);
#else
        if (!plob_mat_stage_parallel(e, s) || nthreads <= 1) {
            j.chunk = h;
            mworker(&j);
        } else {
            pthread_t th[256];
            int i, started = 0;
            pthread_mutex_init(&j.lock, NULL);
            for (i = 1; i < nthreads && i < 256; i++)
                if (pthread_create(&th[started], NULL, mworker, &j) == 0) started++;
            mworker(&j);
            for (i = 0; i < started; i++) pthread_join(th[i], NULL);
            pthread_mutex_destroy(&j.lock);
        }
#endif
    }
}

/* ------------------------------------------------------------------ commands */

static int mat_check(int argc, char **argv) {
    int i, k, bad = 0;
    for (i = 0; i < argc; i++) {
        plob_mat *m = mat_load_file(argv[i], 1);
        plob_mat_info info;
        if (!m) {
            bad = 1;
            continue;
        }
        if (!plob_mat_ok(m)) {
            printf("%s: errors\n", argv[i]);
            bad = 1;
            plob_mat_free(m);
            continue;
        }
        info = plob_mat_get_info(m);
        printf("%s: ok, '%s': tile %g x %g m, texel %g m (reference grid %d x %d), height %g..%g m\n", argv[i], info.name, info.tile[0],
               info.tile[1], info.texel, info.ref_width, info.ref_height, info.height[0], info.height[1]);
        printf("channels:");
        for (k = 0; k < PLOB_CH_COUNT; k++)
            if (plob_mat_channel_given(m, k)) printf(" %s", plob_channel_name(k));
        printf("\n");
        for (k = 0; k < plob_mat_param_count(m); k++) {
            plob_mat_param p = plob_mat_param_get(m, k);
            if (p.ncomp == 3) printf("param %s = [%g, %g, %g]\n", p.name, p.value[0], p.value[1], p.value[2]);
            else if (p.is_switch) printf("param %s = %s\n", p.name, p.value[0] ? "true" : "false");
            else if (p.has_range) printf("param %s = %g (%g..%g)\n", p.name, p.value[0], p.range[0], p.range[1]);
            else printf("param %s = %g\n", p.name, p.value[0]);
        }
        if (plob_mat_node_count(m)) {
            printf("nodes:");
            for (k = 0; k < plob_mat_node_count(m); k++) printf(" %s", plob_mat_node_name(m, k));
            printf("\n");
        }
        plob_mat_free(m);
    }
    return bad;
}

static int mat_hash(int argc, char **argv) {
    int i, k, bad = 0;
    for (i = 0; i < argc; i++) {
        plob_mat *m = mat_load_file(argv[i], 0);
        plob_mat_info info;
        plob_mat_eval *e;
        plob_host host = tools_host();
        char err[400];
        uint64_t h = 0xcbf29ce484222325ULL;
        if (!m || !plob_mat_ok(m)) {
            printf("%-16s  %s\n", "error", argv[i]);
            bad = 1;
            plob_mat_free(m);
            continue;
        }
        info = plob_mat_get_info(m);
        e = plob_mat_begin(m, info.ref_width, info.ref_height, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err);
        if (!e) {
            printf("%-16s  %s (%s)\n", "error", argv[i], err);
            bad = 1;
            plob_mat_free(m);
            continue;
        }
        mat_eval_threads(e, info.ref_height, mat_cpus());
        for (k = 0; k < PLOB_CH_COUNT; k++) {
            int nc;
            const float *v = plob_mat_channel(e, k, &nc);
            size_t q, n = (size_t)info.ref_width * (size_t)info.ref_height * (size_t)nc;
            for (q = 0; q < n; q++) {
                uint32_t b;
                memcpy(&b, &v[q], 4);
                h = (h ^ (b & 0xff)) * 0x100000001b3ULL;
                h = (h ^ ((b >> 8) & 0xff)) * 0x100000001b3ULL;
                h = (h ^ ((b >> 16) & 0xff)) * 0x100000001b3ULL;
                h = (h ^ (b >> 24)) * 0x100000001b3ULL;
            }
        }
        printf("%016llx  %s\n", (unsigned long long)h, argv[i]);
        plob_mat_end(e);
        plob_mat_free(m);
    }
    return bad;
}

/* the PNG of a channel: sRGB base color, 16-bit height, 8-bit others */
static int write_channel(const plob_mat_eval *e, int ch, int w, int h, const char *path) {
    int nc = ch == PLOB_CH_NODE ? 0 : plob_channel_components(ch), bits = ch == PLOB_CH_HEIGHT ? 16 : 8, rc;
    size_t q, n;
    uint8_t *px;
    if (!nc) plob_mat_channel(e, ch, &nc);
    n = (size_t)w * (size_t)h * (size_t)nc;
    if (ch == PLOB_CH_ANISOTROPY_DIRECTION) nc = 2;
    px = (uint8_t *)malloc(n * 2 + 1);
    if (!px) return -1;
    if (bits == 16) {
        uint16_t *v = (uint16_t *)malloc(n * 2 + 1);
        if (!v) {
            free(px);
            return -1;
        }
        plob_mat_encode(e, ch, 16, v);
        for (q = 0; q < n; q++) {
            px[2 * q] = (uint8_t)(v[q] >> 8);
            px[2 * q + 1] = (uint8_t)v[q];
        }
        free(v);
    } else if (ch == PLOB_CH_NODE) { /* a node: its values clamped to 0..1, as stored (linear) */
        const float *v = plob_mat_channel(e, ch, NULL);
        for (q = 0; q < n; q++) {
            double x = v[q] < 0 ? 0 : v[q] > 1 ? 1 : v[q];
            px[q] = (uint8_t)(x * 255 + 0.5);
        }
    } else plob_mat_encode(e, ch, 8, px);
    if (nc == 2) { /* PNG has no two-channel color: write RG as RGB with B = 0 */
        uint8_t *rgb = (uint8_t *)malloc((size_t)w * (size_t)h * 3 + 1);
        for (q = 0; rgb && q < (size_t)w * (size_t)h; q++) {
            rgb[3 * q] = px[2 * q];
            rgb[3 * q + 1] = px[2 * q + 1];
            rgb[3 * q + 2] = 0;
        }
        rc = rgb ? rn_png_write_px(path, rgb, w, h, 3, 8) : -1;
        free(rgb);
    } else rc = rn_png_write_px(path, px, w, h, nc, bits);
    free(px);
    return rc;
}

static int mat_export(int argc, char **argv) {
    const char *file = NULL, *dir = "out/mat", *node = NULL;
    int w = 0, h = 0, res = 0, nthreads = 0, i, k, rc = 0;
    plob_mat *m;
    plob_mat_info info;
    plob_mat_eval *e;
    plob_host host = tools_host();
    char err[400], stem[256], path[1200];
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-r") && i + 1 < argc) res = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &w, &h) != 2) w = h = 0;
        } else if (!strcmp(argv[i], "-o") && i + 1 < argc) dir = argv[++i];
        else if (!strcmp(argv[i], "--node") && i + 1 < argc) node = argv[++i];
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) nthreads = atoi(argv[++i]);
        else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            return 2;
        } else file = argv[i];
    }
    if (!file) {
        fprintf(stderr, "usage: plob mat export FILE [-r N | --size WxH] [--node NAME] [--threads N] [-o DIR]\n");
        return 2;
    }
    m = mat_load_file(file, 1);
    if (!m || !plob_mat_ok(m)) {
        fprintf(stderr, "plob: %s has errors\n", file);
        plob_mat_free(m);
        return 1;
    }
    info = plob_mat_get_info(m);
    if (!w || !h) { /* the reference grid, or -r N on the longer side */
        w = info.ref_width;
        h = info.ref_height;
        if (res > 0) {
            double s = (double)res / (w > h ? w : h);
            w = (int)(w * s + 0.5);
            h = (int)(h * s + 0.5);
            if (w < 1) w = 1;
            if (h < 1) h = 1;
        }
    }
    if (nthreads <= 0) nthreads = mat_cpus();
    e = node ? plob_mat_begin_node(m, node, w, h, &host, err, sizeof err)
             : plob_mat_begin(m, w, h, (1u << PLOB_CH_COUNT) - 1, &host, err, sizeof err);
    if (!e) {
        fprintf(stderr, "plob: %s\n", err);
        plob_mat_free(m);
        return 1;
    }
    {
        double t0 = mat_seconds(), t1;
        mat_eval_threads(e, h, nthreads);
        t1 = mat_seconds();
        model_stem(file, stem, sizeof stem);
        if (stem[0] && strlen(stem) > 8 && !strcmp(stem + strlen(stem) - 8, ".plobmat")) stem[strlen(stem) - 8] = 0;
        printf("%s: %d x %d, %d stages, %.2f s on %d thread%s, peak %.0f MB\n", file, w, h, plob_mat_stage_count(e), t1 - t0, nthreads,
               nthreads == 1 ? "" : "s", plob_mat_peak_bytes(e) / 1048576.0);
    }
    for (k = node ? PLOB_CH_NODE : 0; k <= (node ? PLOB_CH_NODE : PLOB_CH_COUNT - 1); k++) {
        if (!node && !plob_mat_channel_given(m, k) && k != PLOB_CH_NORMAL) continue;
        if (!node && k == PLOB_CH_NORMAL && !plob_mat_channel_given(m, PLOB_CH_NORMAL) && !plob_mat_channel_given(m, PLOB_CH_HEIGHT)) continue;
        snprintf(path, sizeof path, "%s/%s.%s.png", dir, stem, node ? node : plob_channel_name(k));
        if (make_parent_dirs(path) != 0 || write_channel(e, k, w, h, path) != 0) {
            fprintf(stderr, "plob: can't write %s\n", path);
            rc = 1;
        } else printf("  wrote %s\n", path);
    }
    plob_mat_end(e);
    plob_mat_free(m);
    return rc;
}

int cmd_mat(int argc, char **argv) {
    if (argc >= 1 && !strcmp(argv[0], "check")) return mat_check(argc - 1, argv + 1);
    if (argc >= 1 && !strcmp(argv[0], "export")) return mat_export(argc - 1, argv + 1);
    if (argc >= 1 && !strcmp(argv[0], "hash")) return mat_hash(argc - 1, argv + 1);
    if (argc >= 1 && !strcmp(argv[0], "render")) return mat_render(argc - 1, argv + 1);
    fprintf(stderr, "usage: plob mat check FILE... | export FILE [opts] | hash FILE... | render FILE [opts]\n");
    return 2;
}
