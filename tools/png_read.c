/* png_read: PNG files to RGBA8 for the tools (textures in plob render / uv / export, Studio). The
 * decoding is the library's (plob_png_decode, spec/files.md): every PNG, any bit depth, interlaced
 * or not. 16-bit samples are rounded to 8 bits here, for display. A key >= 0 makes that palette
 * index transparent, as a texture's `key:` declares. */
#include "render.h"
#include "plob3d.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return -1;
}

int rn_png_decode_ex(const uint8_t *data, size_t n, int key, rn_rgba *out, char *err, size_t errlen) {
    uint16_t *px;
    int w, h;
    size_t i, count;
    if (!out) return fail(err, errlen, "no output");
    out->w = out->h = 0;
    out->rgba = NULL;
    if (plob_png_decode(data, n, key, &w, &h, &px, err, errlen) != 0) return -1;
    count = (size_t)w * (size_t)h * 4;
    out->rgba = (uint8_t *)malloc(count);
    if (!out->rgba) {
        plob_free(px);
        return fail(err, errlen, "out of memory");
    }
    for (i = 0; i < count; i++) out->rgba[i] = (uint8_t)(((unsigned)px[i] * 255u + 32767u) / 65535u);
    plob_free(px);
    out->w = w;
    out->h = h;
    return 0;
}

int rn_png_decode(const uint8_t *data, size_t n, rn_rgba *out, char *err, size_t errlen) {
    return rn_png_decode_ex(data, n, -1, out, err, errlen);
}

int rn_png_load_ex(const char *path, int key, rn_rgba *out, char *err, size_t errlen) {
    FILE *f;
    long n;
    uint8_t *data;
    int rc;
    if (out) {
        out->w = out->h = 0;
        out->rgba = NULL;
    }
    f = fopen(path, "rb");
    if (!f) return fail(err, errlen, "can't open %s", path);
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return fail(err, errlen, "can't read %s", path);
    }
    data = (uint8_t *)malloc((size_t)n + 1);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) {
        free(data);
        fclose(f);
        return fail(err, errlen, "can't read %s", path);
    }
    fclose(f);
    rc = rn_png_decode_ex(data, (size_t)n, key, out, err, errlen);
    free(data);
    return rc;
}

int rn_png_load(const char *path, rn_rgba *out, char *err, size_t errlen) { return rn_png_load_ex(path, -1, out, err, errlen); }

void rn_rgba_free(rn_rgba *img) {
    if (!img) return;
    free(img->rgba);
    img->rgba = NULL;
    img->w = img->h = 0;
}
