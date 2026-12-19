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

int mat_parse_param(const char *arg, char *name, size_t nn, double *v, int *n) {
    const char *eq = strchr(arg, '=');
    const char *s;
    char *end;
    if (!eq || eq == arg || (size_t)(eq - arg) >= nn) return 0;
    memcpy(name, arg, (size_t)(eq - arg));
    name[eq - arg] = 0;
    s = eq + 1;
    if (!strcmp(s, "true")) {
        v[0] = 1;
        *n = 1;
        return 1;
    }
    if (!strcmp(s, "false")) {
        v[0] = 0;
        *n = 1;
        return 1;
    }
    *n = 0;
    if (*s == '[') s++;
    for (;;) {
        while (*s == ' ') s++;
        v[*n] = strtod(s, &end);
        if (end == s) return 0;
        (*n)++;
        s = end;
        while (*s == ' ') s++;
        if (*s == ',' && *n < 3) {
            s++;
            continue;
        }
        if (*s == ']') s++;
        return *s == 0;
    }
}

int mat_render(int argc, char **argv) {
    const char *file = NULL, *outp = NULL, *node = NULL, *pargs[MAT_MAX_PARAMS];
    int npargs = 0, cw = 480, chh = 400, cap = 0, nthreads = 0, i, k, rc = 0, view = -1;
    plob_mat *m;
    rn_image im;
    double tm[4];
    char err[400], out[1200], stem[256];
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) outp = argv[++i];
        else if (!strcmp(argv[i], "--node") && i + 1 < argc) node = argv[++i];
        else if (!strcmp(argv[i], "--view") && i + 1 < argc) {
            const char *vn = argv[++i];
            for (view = 0; view < MAT_VIEW_COUNT && strcmp(mat_view_names[view], vn); view++) {
            }
            if (view == MAT_VIEW_COUNT) {
                fprintf(stderr, "plob: --view is one of cube, sphere, tiles, raking, grazing, maps\n");
                return 2;
            }
            cw = 960; /* one view, larger */
            chh = 800;
        } else if (!strcmp(argv[i], "--param") && i + 1 < argc) {
            if (npargs < MAT_MAX_PARAMS) pargs[npargs++] = argv[i + 1];
            i++;
        } else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &cw, &chh) != 2 || cw < 160 || chh < 140 || cw > 4000 || chh > 4000) {
                fprintf(stderr, "plob: --size wants a cell size WxH, from 160x140 to 4000x4000\n");
                return 2;
            }
        } else if (!strcmp(argv[i], "-r") && i + 1 < argc) cap = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--threads") && i + 1 < argc) nthreads = atoi(argv[++i]);
        else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            return 2;
        } else file = argv[i];
    }
    if (!file) {
        fprintf(stderr, "usage: plob mat render FILE [-o OUT.png] [--node NAME] [--view NAME] [--param NAME=VALUE]... [--size WxH] [-r N] [--threads N]\n");
        return 2;
    }
    if (nthreads <= 0) nthreads = mat_cpus();
    m = mat_load_file(file, 1);
    if (!m || !plob_mat_ok(m)) {
        fprintf(stderr, "plob: %s has errors\n", file);
        plob_mat_free(m);
        return 1;
    }
    for (i = 0; i < npargs; i++) {
        char name[128];
        double v[3];
        int n;
        if (!mat_parse_param(pargs[i], name, sizeof name, v, &n)) {
            fprintf(stderr, "plob: --param wants NAME=VALUE (a number, true, false, or r,g,b), not '%s'\n", pargs[i]);
            plob_mat_free(m);
            return 2;
        }
        if (plob_mat_set_param(m, name, v, n, err, sizeof err) != 0) {
            fprintf(stderr, "plob: %s: %s\n", file, err);
            plob_mat_free(m);
            return 1;
        }
    }
    if (mat_sheet(m, file, node, view, NULL, cw, chh, cap, nthreads, &im, tm, err, sizeof err) != 0) {
        fprintf(stderr, "plob: %s\n", err);
        if (node) {
            fprintf(stderr, "nodes:");
            for (k = 0; k < plob_mat_node_count(m); k++) fprintf(stderr, " %s", plob_mat_node_name(m, k));
            fprintf(stderr, "\n");
        }
        plob_mat_free(m);
        return 1;
    }
    if (outp) snprintf(out, sizeof out, "%s", outp);
    else {
        model_stem(file, stem, sizeof stem);
        if (strlen(stem) > 8 && !strcmp(stem + strlen(stem) - 8, ".plobmat")) stem[strlen(stem) - 8] = 0;
        char vs[32] = "";
        if (view >= 0) snprintf(vs, sizeof vs, ".%s", mat_view_names[view]);
        if (node) snprintf(out, sizeof out, "out/mat/%s.node.%s%s.png", stem, node, vs);
        else snprintf(out, sizeof out, "out/mat/%s%s.png", stem, vs);
    }
    if (make_parent_dirs(out) != 0 || rn_png_write(out, &im) != 0) {
        fprintf(stderr, "plob: can't write %s\n", out);
        rc = 1;
    } else
        printf("wrote %s (%d x %d): evaluated %d x %d in %.2f s, drew in %.2f s, %d thread%s\n", out, im.w, im.h, (int)tm[2], (int)tm[3], tm[0], tm[1],
               nthreads, nthreads == 1 ? "" : "s");
    free(im.rgb);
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
