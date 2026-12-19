/* png_read: PNG decoder for the tools (textures for plob render / uv / bake / export).
 *
 * Reads every non-interlaced PNG: grayscale (1/2/4/8/16 bit), RGB (8/16), palette (1/2/4/8 bit,
 * with tRNS alpha; old games' texture pages are 8-bit palettized), gray + alpha and RGBA
 * (8/16), all five row filters, and the zlib stream (stored, fixed and dynamic Huffman blocks).
 * 16-bit samples are rounded to 8 bits. The output is always RGBA8, rows top to bottom.
 * Interlaced (Adam7) files are rejected with a message saying so. Everything is integer code with
 * bounds checks: a broken file gives an error, never a crash.
 *
 * RN_PNG_KEY_INDEX0: in a palette image without a tRNS chunk, palette index 0 is transparent.
 * That is how some games' texture pages mark the holes of see-through
 * polygons: index 0 (yellow, 255 255 0) is the colour key; the PNGs carry no alpha.
 */
#include "render.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SIDE 16384
#define MAX_PIXELS (64u * 1024u * 1024u)

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return -1;
}

/* ------------------------------------------------------------------ inflate (RFC 1950/1951) */

typedef struct zin {
    const uint8_t *p, *end;
    uint64_t bits;
    int nb;      /* valid bits in `bits` */
    int over;    /* bytes of zero padding read past the end */
    uint8_t *out;
    size_t n, cap; /* cap: exact expected size (PNG knows it) */
    const char *err;
} zin;

static void refill(zin *z) {
    while (z->nb <= 56) {
        uint64_t byte = 0;
        if (z->p < z->end) byte = *z->p++;
        else z->over++;
        z->bits |= byte << z->nb;
        z->nb += 8;
    }
}

static unsigned getbits(zin *z, int n) { /* n <= 32 */
    unsigned v;
    if (n == 0) return 0;
    if (z->nb < n) refill(z);
    v = (unsigned)(z->bits & ((1ull << n) - 1));
    z->bits >>= n;
    z->nb -= n;
    return v;
}

/* Full 15-bit lookup: entry = sym << 4 | length (0: no such code). */
typedef struct htab {
    uint16_t e[1 << 15];
} htab;

static int build(htab *t, const uint8_t *len, int n) {
    int count[16], next[16], sym, l, code = 0, left = 1;
    memset(count, 0, sizeof count);
    memset(t->e, 0, sizeof t->e);
    for (sym = 0; sym < n; sym++) count[len[sym]]++;
    count[0] = 0;
    for (l = 1; l < 16; l++) {
        left = left * 2 - count[l];
        if (left < 0) return -1; /* over-subscribed */
    }
    next[1] = 0;
    for (l = 1; l < 15; l++) {
        code = (code + count[l]) << 1;
        next[l + 1] = code;
    }
    for (sym = 0; sym < n; sym++) {
        int L = len[sym], c, r = 0, k, step, i;
        if (!L) continue;
        c = next[L]++;
        for (k = 0; k < L; k++) r |= ((c >> k) & 1) << (L - 1 - k); /* codes are read LSB first */
        step = 1 << L;
        for (i = r; i < (1 << 15); i += step) t->e[i] = (uint16_t)(sym << 4 | L);
    }
    return 0;
}

static int decode(zin *z, const htab *t) {
    unsigned e;
    if (z->nb < 15) refill(z);
    e = t->e[z->bits & 0x7FFF];
    if (!(e & 15)) {
        z->err = "corrupt compressed data (invalid Huffman code)";
        return -1;
    }
    z->bits >>= e & 15;
    z->nb -= (int)(e & 15);
    return (int)(e >> 4);
}

static const uint16_t lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int codes(zin *z, const htab *lt, const htab *dt) {
    for (;;) {
        int sym = decode(z, lt);
        if (sym < 0) return -1;
        if (sym < 256) {
            if (z->n >= z->cap) {
                z->err = "more image data than the header says";
                return -1;
            }
            z->out[z->n++] = (uint8_t)sym;
        } else if (sym == 256) {
            return 0;
        } else {
            unsigned len, dist;
            size_t i;
            sym -= 257;
            if (sym >= 29) {
                z->err = "corrupt compressed data (bad length code)";
                return -1;
            }
            len = lbase[sym] + getbits(z, lext[sym]);
            sym = decode(z, dt);
            if (sym < 0) return -1;
            if (sym >= 30) {
                z->err = "corrupt compressed data (bad distance code)";
                return -1;
            }
            dist = dbase[sym] + getbits(z, dext[sym]);
            if (dist > z->n) {
                z->err = "corrupt compressed data (distance too far back)";
                return -1;
            }
            if (z->n + len > z->cap) {
                z->err = "more image data than the header says";
                return -1;
            }
            for (i = 0; i < len; i++, z->n++) z->out[z->n] = z->out[z->n - dist];
        }
        if (z->over > 8) {
            z->err = "truncated compressed data";
            return -1;
        }
    }
}

static int inflate_zlib(zin *z, htab *lt, htab *dt) {
    unsigned cmf, flg, last;
    cmf = getbits(z, 8);
    flg = getbits(z, 8);
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) {
        z->err = "bad zlib header";
        return -1;
    }
    do {
        unsigned type;
        last = getbits(z, 1);
        type = getbits(z, 2);
        if (type == 0) {
            unsigned len, nlen;
            int buffered;
            getbits(z, z->nb & 7); /* to a byte boundary, then give the buffered bytes back */
            buffered = z->nb / 8;
            if (z->over > buffered) {
                z->err = "truncated compressed data";
                return -1;
            }
            z->p -= buffered - z->over;
            z->bits = 0;
            z->nb = 0;
            z->over = 0;
            if (z->end - z->p < 4) {
                z->err = "truncated compressed data";
                return -1;
            }
            len = (unsigned)z->p[0] | ((unsigned)z->p[1] << 8);
            nlen = (unsigned)z->p[2] | ((unsigned)z->p[3] << 8);
            z->p += 4;
            if (len != (~nlen & 0xFFFFu)) {
                z->err = "corrupt compressed data (stored block length)";
                return -1;
            }
            if (z->n + len > z->cap) {
                z->err = "more image data than the header says";
                return -1;
            }
            if ((size_t)(z->end - z->p) < len) {
                z->err = "truncated compressed data";
                return -1;
            }
            memcpy(z->out + z->n, z->p, len);
            z->n += len;
            z->p += len;
        } else if (type == 1) {
            uint8_t len[320];
            int i;
            for (i = 0; i < 144; i++) len[i] = 8;
            for (; i < 256; i++) len[i] = 9;
            for (; i < 280; i++) len[i] = 7;
            for (; i < 288; i++) len[i] = 8;
            build(lt, len, 288);
            for (i = 0; i < 30; i++) len[i] = 5;
            build(dt, len, 30);
            if (codes(z, lt, dt)) return -1;
        } else if (type == 2) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t len[320];
            unsigned nlen = getbits(z, 5) + 257, ndist = getbits(z, 5) + 1, ncode = getbits(z, 4) + 4, i = 0;
            if (nlen > 286 || ndist > 30) {
                z->err = "corrupt compressed data (code counts)";
                return -1;
            }
            memset(len, 0, sizeof len);
            for (i = 0; i < ncode; i++) len[order[i]] = (uint8_t)getbits(z, 3);
            if (build(lt, len, 19)) {
                z->err = "corrupt compressed data (code length code)";
                return -1;
            }
            i = 0;
            while (i < nlen + ndist) {
                int sym = decode(z, lt);
                unsigned rep, val = 0;
                if (sym < 0) return -1;
                if (sym < 16) {
                    len[i++] = (uint8_t)sym;
                    continue;
                }
                if (sym == 16) {
                    if (i == 0) {
                        z->err = "corrupt compressed data (repeat with no previous length)";
                        return -1;
                    }
                    val = len[i - 1];
                    rep = 3 + getbits(z, 2);
                } else if (sym == 17) rep = 3 + getbits(z, 3);
                else rep = 11 + getbits(z, 7);
                if (i + rep > nlen + ndist) {
                    z->err = "corrupt compressed data (too many code lengths)";
                    return -1;
                }
                while (rep--) len[i++] = (uint8_t)val;
                if (z->over > 8) {
                    z->err = "truncated compressed data";
                    return -1;
                }
            }
            if (len[256] == 0) {
                z->err = "corrupt compressed data (no end-of-block code)";
                return -1;
            }
            if (build(lt, len, (int)nlen) || build(dt, len + nlen, (int)ndist)) {
                z->err = "corrupt compressed data (over-subscribed code)";
                return -1;
            }
            if (codes(z, lt, dt)) return -1;
        } else {
            z->err = "corrupt compressed data (block type 3)";
            return -1;
        }
        if (z->over > 8) {
            z->err = "truncated compressed data";
            return -1;
        }
    } while (!last);
    return 0;
}

/* ------------------------------------------------------------------ PNG */

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static uint32_t crc_tab[256];
static int crc_init_done;

static uint32_t crc32_of(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    if (!crc_init_done) {
        uint32_t k, v;
        int b;
        for (k = 0; k < 256; k++) {
            v = k;
            for (b = 0; b < 8; b++) v = (v & 1) ? 0xEDB88320u ^ (v >> 1) : v >> 1;
            crc_tab[k] = v;
        }
        crc_init_done = 1;
    }
    for (i = 0; i < n; i++) c = crc_tab[(c ^ p[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

static int paeth(int a, int b, int c) {
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Sample i (0-based) of a row at the given bit depth (1, 2, 4, 8, 16: 16 returns the full value). */
static unsigned sample(const uint8_t *row, size_t i, int depth) {
    switch (depth) {
    case 1: return (row[i >> 3] >> (7 - (i & 7))) & 1;
    case 2: return (row[i >> 2] >> (6 - 2 * (i & 3))) & 3;
    case 4: return (row[i >> 1] >> (4 - 4 * (i & 1))) & 15;
    case 8: return row[i];
    default: return ((unsigned)row[2 * i] << 8) | row[2 * i + 1];
    }
}

static uint8_t to8(unsigned v, int depth) {
    switch (depth) {
    case 1: return (uint8_t)(v * 255);
    case 2: return (uint8_t)(v * 85);
    case 4: return (uint8_t)(v * 17);
    case 8: return (uint8_t)v;
    default: return (uint8_t)((v * 255u + 32767u) / 65535u);
    }
}

int rn_png_decode_ex(const uint8_t *data, size_t n, int flags, rn_rgba *out, char *err, size_t errlen) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t pos = 8, idat_n = 0, idat_cap = 0, stride, need, y, x;
    uint8_t *idat = NULL, *raw = NULL, *prev = NULL, plte[256][4];
    unsigned w = 0, h = 0, nplte = 0, ntrns = 0, key[3] = {0, 0, 0};
    int depth = 0, ctype = -1, channels = 0, bpp, have_key = 0, seen_iend = 0, rc = -1;
    htab *tabs = NULL;
    zin z;

    if (!out) return fail(err, errlen, "no output");
    out->w = out->h = 0;
    out->rgba = NULL;
    if (!data || n < 8 || memcmp(data, sig, 8) != 0) return fail(err, errlen, "not a PNG file");
    memset(plte, 0, sizeof plte);
    while (pos + 12 <= n) {
        uint32_t len = be32(data + pos);
        const uint8_t *type = data + pos + 4, *d = data + pos + 8;
        if (len > n - pos - 12) {
            fail(err, errlen, "truncated file (chunk %.4s)", (const char *)type);
            goto done;
        }
        if (!(type[0] & 0x20) && crc32_of(type, (size_t)len + 4) != be32(d + len)) {
            fail(err, errlen, "corrupt file (bad CRC in chunk %.4s)", (const char *)type);
            goto done;
        }
        if (pos == 8) {
            if (memcmp(type, "IHDR", 4) != 0 || len != 13) {
                fail(err, errlen, "missing IHDR");
                goto done;
            }
            w = be32(d);
            h = be32(d + 4);
            depth = d[8];
            ctype = d[9];
            if (d[10] != 0 || d[11] != 0) {
                fail(err, errlen, "unknown compression or filter method");
                goto done;
            }
            if (d[12] != 0) {
                fail(err, errlen, "interlaced PNGs are not supported; save it without interlacing (e.g. `magick in.png -interlace none out.png`)");
                goto done;
            }
            switch (ctype) {
            case 0: channels = 1; break;
            case 2: channels = 3; break;
            case 3: channels = 1; break;
            case 4: channels = 2; break;
            case 6: channels = 4; break;
            default: fail(err, errlen, "unknown color type %d", ctype); goto done;
            }
            if (!((depth == 8) || (depth == 16 && ctype != 3) || ((depth == 1 || depth == 2 || depth == 4) && (ctype == 0 || ctype == 3)))) {
                fail(err, errlen, "unsupported bit depth %d for color type %d", depth, ctype);
                goto done;
            }
            if (w == 0 || h == 0 || w > MAX_SIDE || h > MAX_SIDE || (uint64_t)w * h > MAX_PIXELS) {
                fail(err, errlen, "image size %ux%u is out of range", w, h);
                goto done;
            }
        } else if (!memcmp(type, "PLTE", 4)) {
            unsigned i;
            if (len % 3 || len > 768) {
                fail(err, errlen, "bad palette");
                goto done;
            }
            nplte = len / 3;
            for (i = 0; i < nplte; i++) {
                plte[i][0] = d[3 * i];
                plte[i][1] = d[3 * i + 1];
                plte[i][2] = d[3 * i + 2];
                plte[i][3] = 255;
            }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (ctype == 3) {
                unsigned i;
                ntrns = len > 256 ? 256 : len;
                for (i = 0; i < ntrns; i++) plte[i][3] = d[i];
            } else if (ctype == 0 && len >= 2) {
                key[0] = ((unsigned)d[0] << 8) | d[1];
                have_key = 1;
            } else if (ctype == 2 && len >= 6) {
                key[0] = ((unsigned)d[0] << 8) | d[1];
                key[1] = ((unsigned)d[2] << 8) | d[3];
                key[2] = ((unsigned)d[4] << 8) | d[5];
                have_key = 1;
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (idat_n + len > idat_cap) {
                uint8_t *q;
                idat_cap = (idat_n + len) * 2 + 4096;
                q = (uint8_t *)realloc(idat, idat_cap);
                if (!q) {
                    fail(err, errlen, "out of memory");
                    goto done;
                }
                idat = q;
            }
            memcpy(idat + idat_n, d, len);
            idat_n += len;
        } else if (!memcmp(type, "IEND", 4)) {
            seen_iend = 1;
            break;
        } else if (!(type[0] & 0x20)) {
            fail(err, errlen, "unknown critical chunk %.4s", (const char *)type);
            goto done;
        }
        pos += 12 + (size_t)len;
    }
    if (ctype < 0) {
        fail(err, errlen, "missing IHDR");
        goto done;
    }
    if (!idat_n) {
        fail(err, errlen, "no image data (IDAT)");
        goto done;
    }
    if (ctype == 3 && !nplte) {
        fail(err, errlen, "palette image without a palette (PLTE)");
        goto done;
    }
    if (ctype == 3 && !ntrns && (flags & RN_PNG_KEY_INDEX0)) plte[0][3] = 0;
    (void)seen_iend; /* a missing IEND after complete image data is tolerated */

    stride = ((size_t)w * (size_t)channels * (size_t)depth + 7) / 8;
    bpp = (channels * depth + 7) / 8;
    need = (stride + 1) * (size_t)h;
    raw = (uint8_t *)malloc(need);
    prev = (uint8_t *)calloc(stride, 1);
    tabs = (htab *)malloc(sizeof(htab) * 2);
    out->rgba = (uint8_t *)malloc((size_t)w * (size_t)h * 4);
    if (!raw || !prev || !tabs || !out->rgba) {
        fail(err, errlen, "out of memory");
        goto done;
    }
    memset(&z, 0, sizeof z);
    z.p = idat;
    z.end = idat + idat_n;
    z.out = raw;
    z.cap = need;
    if (inflate_zlib(&z, &tabs[0], &tabs[1]) != 0) {
        fail(err, errlen, "%s", z.err ? z.err : "corrupt compressed data");
        goto done;
    }
    if (z.n != need) {
        fail(err, errlen, "image data is %s than the header says", z.n < need ? "shorter" : "longer");
        goto done;
    }

    /* unfilter in place (each row's filter byte stays at its start) */
    for (y = 0; y < h; y++) {
        uint8_t *row = raw + y * (stride + 1) + 1;
        const uint8_t *up = y ? row - (stride + 1) : prev;
        int ft = row[-1];
        switch (ft) {
        case 0: break;
        case 1:
            for (x = (size_t)bpp; x < stride; x++) row[x] = (uint8_t)(row[x] + row[x - (size_t)bpp]);
            break;
        case 2:
            for (x = 0; x < stride; x++) row[x] = (uint8_t)(row[x] + up[x]);
            break;
        case 3:
            for (x = 0; x < stride; x++) {
                int a = x >= (size_t)bpp ? row[x - (size_t)bpp] : 0;
                row[x] = (uint8_t)(row[x] + ((a + up[x]) >> 1));
            }
            break;
        case 4:
            for (x = 0; x < stride; x++) {
                int a = x >= (size_t)bpp ? row[x - (size_t)bpp] : 0, c = x >= (size_t)bpp ? up[x - (size_t)bpp] : 0;
                row[x] = (uint8_t)(row[x] + paeth(a, up[x], c));
            }
            break;
        default: fail(err, errlen, "bad row filter %d", ft); goto done;
        }
    }

    /* to RGBA8 */
    for (y = 0; y < h; y++) {
        const uint8_t *row = raw + y * (stride + 1) + 1;
        uint8_t *o = out->rgba + y * (size_t)w * 4;
        for (x = 0; x < w; x++, o += 4) {
            unsigned s0, s1, s2;
            switch (ctype) {
            case 0:
                s0 = sample(row, x, depth);
                o[0] = o[1] = o[2] = to8(s0, depth);
                o[3] = have_key && s0 == key[0] ? 0 : 255;
                break;
            case 2:
                s0 = sample(row, 3 * x, depth);
                s1 = sample(row, 3 * x + 1, depth);
                s2 = sample(row, 3 * x + 2, depth);
                o[0] = to8(s0, depth);
                o[1] = to8(s1, depth);
                o[2] = to8(s2, depth);
                o[3] = have_key && s0 == key[0] && s1 == key[1] && s2 == key[2] ? 0 : 255;
                break;
            case 3:
                s0 = sample(row, x, depth);
                if (s0 >= nplte) { /* out-of-range index: opaque black, as most decoders do */
                    o[0] = o[1] = o[2] = 0;
                    o[3] = 255;
                } else memcpy(o, plte[s0], 4);
                break;
            case 4:
                o[0] = o[1] = o[2] = to8(sample(row, 2 * x, depth), depth);
                o[3] = to8(sample(row, 2 * x + 1, depth), depth);
                break;
            default:
                o[0] = to8(sample(row, 4 * x, depth), depth);
                o[1] = to8(sample(row, 4 * x + 1, depth), depth);
                o[2] = to8(sample(row, 4 * x + 2, depth), depth);
                o[3] = to8(sample(row, 4 * x + 3, depth), depth);
                break;
            }
        }
    }
    out->w = (int)w;
    out->h = (int)h;
    rc = 0;

done:
    free(idat);
    free(raw);
    free(prev);
    free(tabs);
    if (rc != 0) {
        free(out->rgba);
        out->rgba = NULL;
        out->w = out->h = 0;
    }
    return rc;
}

int rn_png_decode(const uint8_t *data, size_t n, rn_rgba *out, char *err, size_t errlen) {
    return rn_png_decode_ex(data, n, 0, out, err, errlen);
}

int rn_png_load_ex(const char *path, int flags, rn_rgba *out, char *err, size_t errlen) {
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
    rc = rn_png_decode_ex(data, (size_t)n, flags, out, err, errlen);
    free(data);
    return rc;
}

int rn_png_load(const char *path, rn_rgba *out, char *err, size_t errlen) { return rn_png_load_ex(path, 0, out, err, errlen); }

void rn_rgba_free(rn_rgba *img) {
    if (!img) return;
    free(img->rgba);
    img->rgba = NULL;
    img->w = img->h = 0;
}
