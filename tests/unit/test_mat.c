/* Material files (spec/materials.md): the language's errors, evaluation independent of how rows
 * are split, seamless repeats, the coordinate fields, parameters, and node previews. */
#include "plob3d.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(c)                                                         \
    do {                                                                 \
        if (!(c)) {                                                      \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);          \
            failures++;                                                  \
        }                                                                \
    } while (0)

static plob_mat *load(const char *src) { return plob_mat_load(src, strlen(src), "test.plobmat"); }

static void expect_error(const char *name, const char *src, const char *code, int line) {
    plob_mat *m = load(src);
    int i, found = 0;
    for (i = 0; i < plob_mat_diag_count(m); i++) {
        const plob_diag *d = plob_mat_diag(m, i);
        if (d->severity == PLOB_ERROR && !strcmp(d->code, code) && (line == 0 || d->line == line)) found = 1;
    }
    if (!found || plob_mat_ok(m)) {
        printf("FAIL %s: expected [%s] at line %d; got:", name, code, line);
        for (i = 0; i < plob_mat_diag_count(m); i++) printf(" [%s] line %d: %s;", plob_mat_diag(m, i)->code, plob_mat_diag(m, i)->line, plob_mat_diag(m, i)->message);
        printf("\n");
        failures++;
    }
    plob_mat_free(m);
}

/* Evaluate every channel; mode 0: one call per stage, 1: rows in reverse, one at a time. */
static float *eval_all(plob_mat *m, int w, int h, int mode, int ch, int *nc) {
    char err[200];
    plob_mat_eval *e = plob_mat_begin(m, w, h, (1u << PLOB_CH_COUNT) - 1, NULL, err, sizeof err);
    const float *v;
    float *copy;
    int s, y;
    if (!e) {
        printf("FAIL begin: %s\n", err);
        failures++;
        return NULL;
    }
    for (s = 0; s < plob_mat_stage_count(e); s++) {
        plob_mat_stage_begin(e, s);
        if (mode == 0) plob_mat_rows(e, s, 0, h);
        else
            for (y = h - 1; y >= 0; y--) plob_mat_rows(e, s, y, y + 1);
    }
    v = plob_mat_channel(e, ch, nc);
    copy = (float *)malloc(sizeof(float) * (size_t)w * (size_t)h * (size_t)*nc);
    memcpy(copy, v, sizeof(float) * (size_t)w * (size_t)h * (size_t)*nc);
    plob_mat_end(e);
    return copy;
}

static const char *BRICK =
    "plobmat 0.1\n"
    "graph 'b', tile: [2, 1.2], texel: 0.01, height: [0, 0.02]\n"
    "param age = 0.3, range: [0, 1]\n"
    "let b = pattern.bricks(columns: 8, rows: 16, mortar: 0.01, bevel: 0.004)\n"
    "let g = levels(noise.fbm(size: 0.4, seed: 4), lo: 0.4, hi: 0.8) * age\n"
    "let height = b.height * 0.012 + blur(noise.cells(size: 0.05, seed: 2).distance, 0.01) * 0.001\n"
    "output baseColor: mix([0.5, 0.2, 0.1], [0.2, 0.2, 0.2], g), height: height, roughness: 0.8 - g * 0.2,\n"
    "       ao: ao.fromHeight(height, radius: 0.02)\n";

int main(void) {
    /* the language */
    expect_error("version", "plob3d 0.1\ngraph 'x', tile: 1\noutput baseColor: 1\n", "version", 1);
    expect_error("graph first", "plobmat 0.1\nlet a = 1\ngraph 'x', tile: 1\noutput baseColor: a\n", "syntax", 2);
    expect_error("no output", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = noise.value(size: 0.1)\n", "syntax", 0);
    expect_error("unknown node", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = noise.fbmm(size: 0.1)\noutput baseColor: a\n", "unknown-name", 3);
    expect_error("unknown option", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = noise.fbm(size: 0.1, octave: 3)\noutput baseColor: a\n",
                 "unknown-option", 3);
    expect_error("missing size", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = noise.perlin(seed: 1)\noutput baseColor: a\n", "arguments", 3);
    expect_error("color plus vector", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = [1, 0, 0] + vector(pos.x, pos.y)\noutput baseColor: a\n",
                 "type", 3);
    expect_error("unknown channel", "plobmat 0.1\ngraph 'x', tile: 1\noutput baseColour: 1\n", "unknown-option", 3);
    expect_error("gray normal", "plobmat 0.1\ngraph 'x', tile: 1\noutput normal: pos.x\n", "type", 3);
    expect_error("rotate 90 on a non-square tile",
                 "plobmat 0.1\ngraph 'x', tile: [2, 1]\nlet a = transform(pos.x, rotate: 90)\noutput roughness: a\n", "arguments", 3);
    expect_error("tile by a fraction", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = tile(pos.x, 1.5)\noutput roughness: a\n", "arguments", 3);
    expect_error("levels hi below lo", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = levels(pos.x, lo: 0.6, hi: 0.4)\noutput roughness: a\n",
                 "arguments", 3);
    expect_error("image path from an expression",
                 "plobmat 0.1\ngraph 'x', tile: 1\nlet p = 'a.png'\nlet a = image(p)\noutput baseColor: a\n", "path", 4);
    expect_error("image path rules", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = image('/abs.png')\noutput baseColor: a\n", "path", 3);
    expect_error("fields and booleans", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = pos.x > 0.5 and pos.y > 0.5\noutput roughness: a\n",
                 "type", 3);
    expect_error("param type", "plobmat 0.1\ngraph 'x', tile: 1\nparam p = 'red'\noutput roughness: 0.5\n", "type", 3);
    expect_error("redefined", "plobmat 0.1\ngraph 'x', tile: 1\nlet a = 1\nlet a = 2\noutput roughness: a\n", "redefined", 4);
    {
        plob_mat *m = load("plobmat 0.1\ngraph 'x', tile: 1\nlet a = noise.fbm(size: 0.2, seed: 3)\nlet b = noise.fbm(size: 0.1, seed: 3)\n"
                           "output roughness: a * b\n");
        int i, warned = 0;
        for (i = 0; i < plob_mat_diag_count(m); i++) warned |= !strcmp(plob_mat_diag(m, i)->code, "seed");
        CHECK(plob_mat_ok(m) && warned); /* two fbm with one seed: a warning, not an error */
        plob_mat_free(m);
    }

    /* evaluation doesn't depend on how rows are split */
    {
        plob_mat *m = load(BRICK);
        int ch, nc1, nc2, same = 1;
        CHECK(plob_mat_ok(m));
        for (ch = 0; ch < PLOB_CH_COUNT; ch++) {
            float *a = eval_all(m, 97, 61, 0, ch, &nc1), *b = eval_all(m, 97, 61, 1, ch, &nc2);
            if (!a || !b || nc1 != nc2 || memcmp(a, b, sizeof(float) * 97 * 61 * (size_t)nc1) != 0) same = 0;
            free(a);
            free(b);
        }
        CHECK(same);
        plob_mat_free(m);
    }

    /* seamless: a generator read one tile further on gives the same values (to binary32 rounding of
     * the positions); a raster node wraps */
    {
        plob_mat *m = load("plobmat 0.1\ngraph 'x', tile: [1, 0.7]\nlet f = noise.fbm(size: 0.13, seed: 9) + noise.cells(size: 0.09).distance\n"
                           "let g = sample(f, pos.x + 1, pos.y - 0.7)\noutput roughness: f, metallic: g\n");
        int nc, i, close = 1;
        float *a = eval_all(m, 64, 45, 0, PLOB_CH_ROUGHNESS, &nc), *b = eval_all(m, 64, 45, 0, PLOB_CH_METALLIC, &nc);
        for (i = 0; a && b && i < 64 * 45; i++)
            if (a[i] - b[i] > 1e-4f || b[i] - a[i] > 1e-4f) close = 0;
        CHECK(close);
        free(a);
        free(b);
        plob_mat_free(m);
    }

    /* points far outside the tile and huge ids are defined (no integer overflow): finite values */
    {
        plob_mat *m = load("plobmat 0.1\ngraph 'x', tile: [1, 0.7]\nlet b = pattern.bricks(columns: 5, rows: 9)\n"
                           "let f = noise.fbm(size: 0.13, seed: 9) + noise.cells(size: 0.09).distance + noise.white(size: 0.2, seed: 1) + b.height\n"
                           "let r = blur(f, 0.05)\nlet big = 1e19 * 1e19\nlet far = pos.x * 1e12 * 1e18 - 0.3 * big\n"
                           "output roughness: sample(f, far, pos.y * -big), metallic: sample(r, far, big), ao: random(far)\n");
        int nc, i, ch, finite = 1;
        CHECK(plob_mat_ok(m));
        for (ch = PLOB_CH_ROUGHNESS; ch <= PLOB_CH_AO; ch++) {
            float *a = eval_all(m, 32, 22, 0, ch, &nc);
            for (i = 0; a && i < 32 * 22; i++)
                if (!(a[i] == a[i] && a[i] - a[i] == 0)) finite = 0;
            CHECK(a != NULL);
            free(a);
        }
        CHECK(finite);
        plob_mat_free(m);
    }

    /* the coordinate fields are the texel centers, and the brick pattern is where it should be */
    {
        plob_mat *m = load("plobmat 0.1\ngraph 'x', tile: [2, 1]\nlet b = pattern.bricks(columns: 2, rows: 2, offset: 0.5, mortar: 0.1)\n"
                           "output roughness: pos.x / 2, metallic: b.mortar, ao: b.id / 4\n");
        int nc;
        float *x = eval_all(m, 8, 4, 0, PLOB_CH_ROUGHNESS, &nc), *mo = eval_all(m, 8, 4, 0, PLOB_CH_METALLIC, &nc);
        float *id = eval_all(m, 8, 4, 0, PLOB_CH_AO, &nc);
        CHECK(x && x[0] == (float)(1.0 / 8 / 2) && x[7] == (float)(15.0 / 8 / 2)); /* centers 0.125 .. 1.875 m */
        /* row 0 (y 0.125): bricks 0 and 1, joint at x = 1 m; row 3 is in the second course, shifted
         * by half a brick, joints at 0.5 and 1.5 m */
        CHECK(mo && mo[0 * 8 + 3] == 0 && mo[0 * 8 + 1] == 0);
        CHECK(id && id[0] == 0 && id[7] == 0.25f && id[3 * 8 + 0] == 0.75f && id[3 * 8 + 4] == 0.5f);
        free(x);
        free(mo);
        free(id);
        plob_mat_free(m);
    }

    /* parameters rebuild the graph; unknown ones are refused */
    {
        plob_mat *m = load(BRICK);
        double v = 0.9;
        char err[200];
        int nc;
        float *a = eval_all(m, 40, 24, 0, PLOB_CH_BASECOLOR, &nc), *b;
        CHECK(plob_mat_param_count(m) == 1 && !strcmp(plob_mat_param_get(m, 0).name, "age"));
        CHECK(!plob_mat_param_get(m, 0).overridden);
        CHECK(plob_mat_set_param(m, "age", &v, 1, err, sizeof err) == 0 && plob_mat_param_get(m, 0).value[0] == 0.9);
        CHECK(plob_mat_param_get(m, 0).overridden);
        b = eval_all(m, 40, 24, 0, PLOB_CH_BASECOLOR, &nc);
        CHECK(a && b && memcmp(a, b, sizeof(float) * 40 * 24 * 3) != 0);
        CHECK(plob_mat_set_param(m, "rust", &v, 1, err, sizeof err) != 0);
        free(a);
        free(b);
        plob_mat_free(m);
    }

    /* a node can be evaluated by itself */
    {
        plob_mat *m = load(BRICK);
        char err[200];
        plob_mat_eval *e = plob_mat_begin_node(m, "height", 30, 18, NULL, err, sizeof err);
        int nc = 0;
        CHECK(e != NULL);
        if (e) {
            plob_mat_run(e);
            CHECK(plob_mat_channel(e, PLOB_CH_NODE, &nc) != NULL && nc == 1);
            plob_mat_end(e);
        }
        CHECK(plob_mat_begin_node(m, "nothing", 30, 18, NULL, err, sizeof err) == NULL);
        e = plob_mat_begin_node(m, "b.mortar", 30, 18, NULL, err, sizeof err); /* a generator's output */
        CHECK(e != NULL);
        plob_mat_end(e);
        plob_mat_free(m);
    }

    /* an image without a host is an error at begin, not a crash */
    {
        plob_mat *m = load("plobmat 0.1\ngraph 'x', tile: 1\nlet a = image('a.png')\noutput baseColor: a\n");
        char err[200];
        CHECK(plob_mat_ok(m) && plob_mat_reference_count(m) == 1 && !strcmp(plob_mat_reference(m, 0).path, "a.png"));
        CHECK(plob_mat_begin(m, 8, 8, 1, NULL, err, sizeof err) == NULL && strstr(err, "host") != NULL);
        plob_mat_free(m);
    }

    printf("test_mat: %s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
