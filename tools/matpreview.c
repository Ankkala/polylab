/* Evaluating material files for the tools: on threads (mat_eval_threads), and as a preview for
 * drawing the models that use them.
 *
 * A material file's preview for drawing models that use it (plob render, plob uv, Studio): the
 * base color times the ambient occlusion, sRGB, with the opacity as alpha, evaluated at most `cap`
 * texels on the long side. It tiles like a texture. */
#if !defined(_WIN32)
#define _DEFAULT_SOURCE 1
#define _DARWIN_C_SOURCE 1
#endif
#include "plob_tools.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#endif

static uint8_t srgb8(double x) {
    x = x < 0 ? 0 : x > 1 ? 1 : x;
    x = x <= 0.0031308 ? 12.92 * x : 1.055 * pow(x, 1 / 2.4) - 0.055;
    return (uint8_t)(x * 255 + 0.5);
}

int mat_preview(const plob_mat *m, int cap, rn_rgba *out, char *err, size_t errlen) {
    plob_mat_info info = plob_mat_get_info(m);
    plob_host host = tools_host();
    plob_mat_eval *ev;
    const float *bc, *ao, *op;
    int w = info.ref_width, h = info.ref_height, nbc, nao, nop, q, c;
    memset(out, 0, sizeof *out);
    if (w > cap || h > cap) {
        double s = (double)cap / (w > h ? w : h);
        w = (int)(w * s + 0.5);
        h = (int)(h * s + 0.5);
        if (w < 1) w = 1;
        if (h < 1) h = 1;
    }
    ev = plob_mat_begin(m, w, h, (1u << PLOB_CH_BASECOLOR) | (1u << PLOB_CH_AO) | (1u << PLOB_CH_OPACITY), &host, err, errlen);
    if (!ev) return 1;
    plob_mat_run(ev);
    bc = plob_mat_channel(ev, PLOB_CH_BASECOLOR, &nbc);
    ao = plob_mat_channel(ev, PLOB_CH_AO, &nao);
    op = plob_mat_channel(ev, PLOB_CH_OPACITY, &nop);
    out->rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!out->rgba) {
        plob_mat_end(ev);
        snprintf(err, errlen, "out of memory");
        return 1;
    }
    out->w = w;
    out->h = h;
    for (q = 0; q < w * h; q++) {
        for (c = 0; c < 3; c++) out->rgba[4 * q + c] = srgb8((double)bc[q * nbc + (nbc == 3 ? c : 0)] * ao[q]);
        out->rgba[4 * q + 3] = (uint8_t)((op[q] < 0 ? 0 : op[q] > 1 ? 1 : op[q]) * 255 + 0.5);
    }
    plob_mat_end(ev);
    return 0;
}

/* ------------------------------------------------------------------ evaluation on threads */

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

