/* A material file's preview for drawing models that use it (plob render, plob uv, Studio): the
 * base color times the ambient occlusion, sRGB, with the opacity as alpha, evaluated at most `cap`
 * texels on the long side. It tiles like a texture. */
#include "plob_tools.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
