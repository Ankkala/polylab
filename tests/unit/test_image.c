/* The library's PNG decoder (spec/files.md) on the fixtures that tests/unit/fixtures/make_fixtures.py
 * writes: every sample is checked against the formula the generator used. */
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

static uint8_t *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    long len;
    uint8_t *d;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    d = (uint8_t *)malloc((size_t)len + 1);
    if (d && fread(d, 1, (size_t)len, f) != (size_t)len) {
        free(d);
        d = NULL;
    }
    fclose(f);
    *n = (size_t)len;
    return d;
}

/* Decode a fixture; NULL (and a failure) if it can't be. */
static uint16_t *decode(const char *name, int key, int w_expect, int h_expect) {
    char path[256], err[256];
    size_t n = 0;
    uint8_t *d;
    uint16_t *px = NULL;
    int w = 0, h = 0;
    snprintf(path, sizeof path, "tests/unit/fixtures/%s", name);
    d = read_all(path, &n);
    if (!d) {
        printf("FAIL can't read %s (run from the repository root)\n", path);
        failures++;
        return NULL;
    }
    if (plob_png_decode(d, n, key, &w, &h, &px, err, sizeof err) != 0) {
        printf("FAIL %s: %s\n", name, err);
        failures++;
    } else if (w != w_expect || h != h_expect) {
        printf("FAIL %s: %dx%d, expected %dx%d\n", name, w, h, w_expect, h_expect);
        failures++;
    }
    free(d);
    return px;
}

int main(void) {
    uint16_t *px;
    int x, y, c, ok;

    /* 16-bit RGB: samples kept at full precision, alpha opaque */
    px = decode("rgb16.png", -1, 4, 3);
    ok = px != NULL;
    for (y = 0; ok && y < 3; y++)
        for (x = 0; x < 4; x++) {
            for (c = 0; c < 3; c++)
                if (px[4 * (y * 4 + x) + c] != (uint16_t)((x * 4000 + y * 700 + c * 13) & 0xffff)) ok = 0;
            if (px[4 * (y * 4 + x) + 3] != 65535) ok = 0;
        }
    CHECK(ok);
    plob_free(px);

    /* 2-bit gray: v * 65535 / 3 */
    px = decode("gray2.png", -1, 5, 2);
    ok = px != NULL;
    for (y = 0; ok && y < 2; y++)
        for (x = 0; x < 5; x++)
            for (c = 0; c < 3; c++)
                if (px[4 * (y * 5 + x) + c] != (uint16_t)(((x + y) % 4) * 21845)) ok = 0;
    CHECK(ok);
    plob_free(px);

    /* interlaced (Adam7) RGBA8: every pixel lands where it belongs, 8-bit samples times 257 */
    px = decode("adam7.png", -1, 9, 7);
    ok = px != NULL;
    for (y = 0; ok && y < 7; y++)
        for (x = 0; x < 9; x++) {
            const uint16_t *p = px + 4 * (y * 9 + x);
            if (p[0] != x * 25 * 257 || p[1] != y * 30 * 257 || p[2] != ((x * y * 7) % 256) * 257 || p[3] != (200 + x) * 257) ok = 0;
        }
    CHECK(ok);
    plob_free(px);

    /* palette: as stored, and with a declared transparent index */
    px = decode("palette.png", -1, 4, 1);
    CHECK(px && px[0] == 65535 && px[1] == 65535 && px[2] == 0 && px[3] == 65535); /* index 0: yellow */
    CHECK(px && px[4] == 200 * 257 && px[7] == 65535);                            /* index 1 */
    plob_free(px);
    px = decode("palette.png", 1, 4, 1);
    CHECK(px && px[3] == 65535 && px[7] == 0 && px[11] == 65535 && px[15] == 65535); /* index 1 keyed out */
    plob_free(px);

    /* gray with a tRNS colour: that value is transparent */
    px = decode("graykey.png", -1, 3, 1);
    CHECK(px && px[3] == 65535 && px[7] == 0 && px[11] == 65535 && px[4] == 100 * 257);
    plob_free(px);

    /* broken input gives an error, never a crash */
    {
        static const uint8_t junk[] = {0x89, 'P', 'N', 'G', 13, 10, 26, 10, 0, 0, 0, 13, 'I', 'H', 'D', 'R'};
        char err[128];
        int w, h;
        uint16_t *q = NULL;
        CHECK(plob_png_decode(junk, sizeof junk, -1, &w, &h, &q, err, sizeof err) != 0 && q == NULL);
        CHECK(plob_png_decode((const uint8_t *)"GIF89a", 6, -1, &w, &h, &q, err, sizeof err) != 0);
    }

    printf("test_image: %s (%d failure%s)\n", failures ? "FAILED" : "ok", failures, failures == 1 ? "" : "s");
    return failures != 0;
}
