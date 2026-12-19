/* plob bake: compute every bake of a file, in order, and write each texture T of name.plob to
 * name.T.png in the model's project's out/bake/ (tools/paths.c), or in DIR with -o DIR. Rows are
 * split over threads (pthreads; one thread on Windows); the pixels don't depend on the split. A
 * bake that samples a texture gets file textures from disk (relative to the model) and baked ones
 * from earlier bakes of the same run, else from where an earlier `plob bake` wrote them. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1  /* glibc: POSIX + sysconf(_SC_NPROCESSORS_ONLN) under -std=c11 */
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

static double now_s(void) {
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

static int cpu_count(void) {
#if defined(_WIN32)
    return 1;
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    return n > 0 ? (int)n : 1;
#endif
}

/* ------------------------------------------------------------------ the image loader */

typedef struct bake_ctx {
    const plob_result *r;
    const char *model, *dir;
    int ntex;
    rn_rgba *img;      /* per texture: pixels baked in this run or loaded (kept until the end) */
    int *have;
    uint8_t *keyed;    /* per texture: used by a cutout/blend material (palette index 0 transparent) */
} bake_ctx;

static int texture_index(const plob_result *r, const char *name) {
    int i;
    for (i = 0; i < plob_result_texture_count(r); i++)
        if (!strcmp(plob_result_texture(r, i).name, name)) return i;
    return -1;
}

static int load_image(void *user, const plob_texture *tex, plob_image *out) {
    bake_ctx *c = (bake_ctx *)user;
    int i = texture_index(c->r, tex->name);
    char path[1200], err[256];
    if (i < 0) return 1;
    if (!c->have[i]) {
        if (tex->file) texture_file_path(c->model, tex->file, path, sizeof path);
        else baked_texture_path(c->model, c->dir, tex->name, path, sizeof path);
        if (rn_png_load_ex(path, c->keyed && c->keyed[i] ? RN_PNG_KEY_INDEX0 : 0, &c->img[i], err, sizeof err) != 0) {
            fprintf(stderr, "plob: texture '%s': %s\n", tex->name, err);
            return 1;
        }
        c->have[i] = 1;
    }
    out->width = c->img[i].w;
    out->height = c->img[i].h;
    out->rgba = c->img[i].rgba;
    return 0;
}

/* ------------------------------------------------------------------ threads */

typedef struct rows_job {
    plob_baker *b;
    int h, chunk, next;
#if !defined(_WIN32)
    pthread_mutex_t lock;
#endif
} rows_job;

static void *worker(void *arg) {
    rows_job *j = (rows_job *)arg;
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
        if (y0 >= j->h) break;
        plob_bake_rows(j->b, y0, y0 + j->chunk < j->h ? y0 + j->chunk : j->h);
    }
    return NULL;
}

static void run_rows(plob_baker *b, int h, int nthreads) {
    rows_job j;
    memset(&j, 0, sizeof j);
    j.b = b;
    j.h = h;
    j.chunk = h / (nthreads * 8);
    if (j.chunk < 1) j.chunk = 1;
#if defined(_WIN32)
    (void)nthreads;
    worker(&j);
#else
    {
        pthread_t *th = (pthread_t *)malloc(sizeof(pthread_t) * (size_t)nthreads);
        int i, started = 0;
        pthread_mutex_init(&j.lock, NULL);
        for (i = 1; th && i < nthreads; i++)
            if (pthread_create(&th[started], NULL, worker, &j) == 0) started++;
        worker(&j); /* this thread works too */
        for (i = 0; i < started; i++) pthread_join(th[i], NULL);
        pthread_mutex_destroy(&j.lock);
        free(th);
    }
#endif
}

/* ------------------------------------------------------------------ the command */

int cmd_bake(int argc, char **argv) {
    const char *file = NULL, *dir = NULL;
    int nthreads = 0, i, rc = 0, n;
    plob_program *p;
    plob_result *r;
    bake_ctx ctx;
    double t_all;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "--threads") && i + 1 < argc) nthreads = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) dir = argv[++i];
        else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            file = NULL;
            break;
        } else file = argv[i];
    }
    if (!file) {
        fprintf(stderr, "usage: plob bake FILE [--threads N] [-o DIR]\n");
        return 2;
    }
    if (nthreads <= 0) nthreads = cpu_count();
#if defined(_WIN32)
    nthreads = 1;
#endif
    if (nthreads > 256) nthreads = 256;
    p = load_program(file);
    if (!p) return 1;
    r = plob_run(p, PLOB_ALL_STEPS);
    for (i = 0; i < plob_result_diag_count(r); i++)
        if (plob_result_diag(r, i)->severity == PLOB_ERROR) print_diag(stderr, file, plob_result_diag(r, i), p);
    if (!plob_result_ok(r)) {
        fprintf(stderr, "plob: %s has errors; nothing baked\n", file);
        plob_result_free(r);
        plob_program_free(p);
        return 1;
    }
    n = plob_result_bake_count(r);
    if (!n) {
        printf("%s has no bake steps\n", file);
        plob_result_free(r);
        plob_program_free(p);
        return 0;
    }
    memset(&ctx, 0, sizeof ctx);
    ctx.r = r;
    ctx.model = file;
    ctx.dir = dir;
    ctx.ntex = plob_result_texture_count(r);
    ctx.img = (rn_rgba *)calloc((size_t)ctx.ntex + 1, sizeof(rn_rgba));
    ctx.have = (int *)calloc((size_t)ctx.ntex + 1, sizeof(int));
    ctx.keyed = textures_with_alpha(r);
    t_all = now_s();
    for (i = 0; i < n; i++) {
        plob_bake_info bi = plob_result_bake(r, i);
        plob_texture tx = plob_result_texture(r, bi.texture);
        plob_baker *b;
        rn_rgba out;
        char err[512], path[1200];
        double t0 = now_s(), t1, t2;
        baked_texture_path(file, dir, tx.name, path, sizeof path);
        printf("bake %d/%d (step %d): '%s' %s map of '%s' onto '%s', %dx%d", i + 1, n, bi.step, tx.name, bi.map, bi.source, bi.target, bi.width, bi.height);
        fflush(stdout);
        err[0] = 0;
        b = plob_bake_begin(r, i, load_image, &ctx, err, sizeof err);
        if (!b) {
            printf("\n");
            fprintf(stderr, "plob: bake %d failed: %s\n", i + 1, err[0] ? err : "unknown error");
            rc = 1;
            continue;
        }
        t1 = now_s();
        run_rows(b, bi.height, nthreads);
        out.w = bi.width;
        out.h = bi.height;
        out.rgba = (uint8_t *)malloc((size_t)bi.width * (size_t)bi.height * 4);
        if (!out.rgba) {
            printf("\n");
            fprintf(stderr, "plob: out of memory\n");
            rc = 1;
            break;
        }
        plob_bake_end(b, out.rgba);
        t2 = now_s();
        if (make_parent_dirs(path) != 0 || rn_png_write_rgba(path, &out) != 0) {
            printf("\n");
            fprintf(stderr, "plob: can't write %s\n", path);
            rn_rgba_free(&out);
            rc = 1;
            continue;
        }
        printf(": %.2f s (prepare %.2f s, rows %.2f s on %d thread%s) -> %s\n", t2 - t0, t1 - t0, t2 - t1, nthreads, nthreads == 1 ? "" : "s", path);
        /* later bakes that sample this texture get these pixels */
        if (bi.texture >= 0 && bi.texture < ctx.ntex) {
            rn_rgba_free(&ctx.img[bi.texture]);
            ctx.img[bi.texture] = out;
            ctx.have[bi.texture] = 1;
        } else rn_rgba_free(&out);
    }
    printf("baked %d texture%s in %.2f s\n", n, n == 1 ? "" : "s", now_s() - t_all);
    for (i = 0; i < ctx.ntex; i++) rn_rgba_free(&ctx.img[i]);
    free(ctx.img);
    free(ctx.have);
    free(ctx.keyed);
    plob_result_free(r);
    plob_program_free(p);
    return rc;
}
