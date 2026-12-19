/* PNG decoding (spec/files.md): every PNG, any color type and bit depth, interlaced or not, to
 * RGBA16. The library reads no files: the host passes the bytes. Samples are used as stored (gamma
 * and color-profile chunks are ignored); the declaration says what color space they are in.
 * Integer code with bounds checks: a broken file gives an error, never a crash. */
#include "internal.h"

#include <stdarg.h>
#include <stdio.h>

#define PL_PNG_MAX_SIDE 16384
#define PL_PNG_MAX_PIXELS (64u * 1024u * 1024u)

static int img_fail(char *err, size_t errlen, const char *fmt, ...) {
    if (err && errlen) {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return -1;
}


/* ------------------------------------------------------------------ inflate (RFC 1950/1951) */

typedef struct pl_zin {
    const uint8_t *p, *end;
    uint64_t bits;
    int nb;      /* valid bits in `bits` */
    int over;    /* bytes of zero padding read past the end */
    uint8_t *out;
    size_t n, cap; /* cap: exact expected size (PNG knows it) */
    const char *err;
} pl_zin;

static void zin_refill(pl_zin *z) {
    while (z->nb <= 56) {
        uint64_t byte = 0;
        if (z->p < z->end) byte = *z->p++;
        else z->over++;
        z->bits |= byte << z->nb;
        z->nb += 8;
    }
}

static unsigned zin_bits(pl_zin *z, int n) { /* n <= 32 */
    unsigned v;
    if (n == 0) return 0;
    if (z->nb < n) zin_refill(z);
    v = (unsigned)(z->bits & ((1ull << n) - 1));
    z->bits >>= n;
    z->nb -= n;
    return v;
}

/* Full 15-bit lookup: entry = sym << 4 | length (0: no such code). */
typedef struct pl_htab {
    uint16_t e[1 << 15];
} pl_htab;

static int zin_build(pl_htab *t, const uint8_t *len, int n) {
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
        for (k = 0; k < L; k++) r |= ((c >> k) & 1) << (L - 1 - k); /* zin_codes are read LSB first */
        step = 1 << L;
        for (i = r; i < (1 << 15); i += step) t->e[i] = (uint16_t)(sym << 4 | L);
    }
    return 0;
}

static int zin_decode(pl_zin *z, const pl_htab *t) {
    unsigned e;
    if (z->nb < 15) zin_refill(z);
    e = t->e[z->bits & 0x7FFF];
    if (!(e & 15)) {
        z->err = "corrupt compressed data (invalid Huffman code)";
        return -1;
    }
    z->bits >>= e & 15;
    z->nb -= (int)(e & 15);
    return (int)(e >> 4);
}

static const uint16_t zin_lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t zin_lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t zin_dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t zin_dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

static int zin_codes(pl_zin *z, const pl_htab *lt, const pl_htab *dt) {
    for (;;) {
        int sym = zin_decode(z, lt);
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
            len = zin_lbase[sym] + zin_bits(z, zin_lext[sym]);
            sym = zin_decode(z, dt);
            if (sym < 0) return -1;
            if (sym >= 30) {
                z->err = "corrupt compressed data (bad distance code)";
                return -1;
            }
            dist = zin_dbase[sym] + zin_bits(z, zin_dext[sym]);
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

static int zin_inflate(pl_zin *z, pl_htab *lt, pl_htab *dt) {
    unsigned cmf, flg, last;
    cmf = zin_bits(z, 8);
    flg = zin_bits(z, 8);
    if ((cmf & 15) != 8 || (cmf >> 4) > 7 || ((cmf << 8) | flg) % 31 != 0 || (flg & 0x20)) {
        z->err = "bad zlib header";
        return -1;
    }
    do {
        unsigned type;
        last = zin_bits(z, 1);
        type = zin_bits(z, 2);
        if (type == 0) {
            unsigned len, nlen;
            int buffered;
            zin_bits(z, z->nb & 7); /* to a byte boundary, then give the buffered bytes back */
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
            zin_build(lt, len, 288);
            for (i = 0; i < 30; i++) len[i] = 5;
            zin_build(dt, len, 30);
            if (zin_codes(z, lt, dt)) return -1;
        } else if (type == 2) {
            static const uint8_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            uint8_t len[320];
            unsigned nlen = zin_bits(z, 5) + 257, ndist = zin_bits(z, 5) + 1, ncode = zin_bits(z, 4) + 4, i = 0;
            if (nlen > 286 || ndist > 30) {
                z->err = "corrupt compressed data (code counts)";
                return -1;
            }
            memset(len, 0, sizeof len);
            for (i = 0; i < ncode; i++) len[order[i]] = (uint8_t)zin_bits(z, 3);
            if (zin_build(lt, len, 19)) {
                z->err = "corrupt compressed data (code length code)";
                return -1;
            }
            i = 0;
            while (i < nlen + ndist) {
                int sym = zin_decode(z, lt);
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
                    rep = 3 + zin_bits(z, 2);
                } else if (sym == 17) rep = 3 + zin_bits(z, 3);
                else rep = 11 + zin_bits(z, 7);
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
            if (zin_build(lt, len, (int)nlen) || zin_build(dt, len + nlen, (int)ndist)) {
                z->err = "corrupt compressed data (over-subscribed code)";
                return -1;
            }
            if (zin_codes(z, lt, dt)) return -1;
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

static uint32_t png_be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static uint32_t png_crc(const uint8_t *p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int b;
    for (i = 0; i < n; i++) { /* bitwise: no shared table, so no state between calls or threads */
        c ^= p[i];
        for (b = 0; b < 8; b++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
    }
    return ~c;
}

static int png_paeth(int a, int b, int c) {
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

/* Sample i of a row at a bit depth (1, 2, 4, 8 or 16), as stored. */
static unsigned png_sample(const uint8_t *row, size_t i, int depth) {
    switch (depth) {
    case 1: return (row[i >> 3] >> (7 - (i & 7))) & 1;
    case 2: return (row[i >> 2] >> (6 - 2 * (i & 3))) & 3;
    case 4: return (row[i >> 1] >> (4 - 4 * (i & 1))) & 15;
    case 8: return row[i];
    default: return ((unsigned)row[2 * i] << 8) | row[2 * i + 1];
    }
}

/* A sample of `depth` bits scaled exactly to 16 bits: v * 65535 / (2^depth - 1). */
static uint16_t png_to16(unsigned v, int depth) {
    switch (depth) {
    case 1: return (uint16_t)(v * 65535u);
    case 2: return (uint16_t)(v * 21845u);
    case 4: return (uint16_t)(v * 4369u);
    case 8: return (uint16_t)(v * 257u);
    default: return (uint16_t)v;
    }
}

/* Undo the row filters of an image (or interlace pass) of h rows of `stride` bytes, each preceded
 * by its filter byte. Returns 0, or -1 on an unknown filter. */
static int png_unfilter(uint8_t *raw, size_t stride, size_t h, int bpp) {
    size_t y, x;
    for (y = 0; y < h; y++) {
        uint8_t *row = raw + y * (stride + 1) + 1;
        const uint8_t *up = y ? row - (stride + 1) : NULL;
        switch (row[-1]) {
        case 0: break;
        case 1:
            for (x = (size_t)bpp; x < stride; x++) row[x] = (uint8_t)(row[x] + row[x - (size_t)bpp]);
            break;
        case 2:
            if (up)
                for (x = 0; x < stride; x++) row[x] = (uint8_t)(row[x] + up[x]);
            break;
        case 3:
            for (x = 0; x < stride; x++) {
                int a = x >= (size_t)bpp ? row[x - (size_t)bpp] : 0, b = up ? up[x] : 0;
                row[x] = (uint8_t)(row[x] + ((a + b) >> 1));
            }
            break;
        case 4:
            for (x = 0; x < stride; x++) {
                int a = x >= (size_t)bpp ? row[x - (size_t)bpp] : 0, b = up ? up[x] : 0;
                int c = up && x >= (size_t)bpp ? up[x - (size_t)bpp] : 0;
                row[x] = (uint8_t)(row[x] + png_paeth(a, b, c));
            }
            break;
        default: return -1;
        }
    }
    return 0;
}

typedef struct png_info {
    int depth, ctype, channels, have_key;
    unsigned nplte, key[3];
    uint16_t plte[256][4];
} png_info;

/* Pixel i of an unfiltered row to RGBA16. */
static void png_pixel(const png_info *pi, const uint8_t *row, size_t i, uint16_t *o) {
    unsigned s0, s1, s2;
    int d = pi->depth;
    switch (pi->ctype) {
    case 0:
        s0 = png_sample(row, i, d);
        o[0] = o[1] = o[2] = png_to16(s0, d);
        o[3] = pi->have_key && s0 == pi->key[0] ? 0 : 65535;
        break;
    case 2:
        s0 = png_sample(row, 3 * i, d);
        s1 = png_sample(row, 3 * i + 1, d);
        s2 = png_sample(row, 3 * i + 2, d);
        o[0] = png_to16(s0, d);
        o[1] = png_to16(s1, d);
        o[2] = png_to16(s2, d);
        o[3] = pi->have_key && s0 == pi->key[0] && s1 == pi->key[1] && s2 == pi->key[2] ? 0 : 65535;
        break;
    case 3:
        s0 = png_sample(row, i, d);
        if (s0 >= pi->nplte) { /* out-of-range index: opaque black, as most decoders do */
            o[0] = o[1] = o[2] = 0;
            o[3] = 65535;
        } else memcpy(o, pi->plte[s0], sizeof(uint16_t) * 4);
        break;
    case 4:
        o[0] = o[1] = o[2] = png_to16(png_sample(row, 2 * i, d), d);
        o[3] = png_to16(png_sample(row, 2 * i + 1, d), d);
        break;
    default:
        o[0] = png_to16(png_sample(row, 4 * i, d), d);
        o[1] = png_to16(png_sample(row, 4 * i + 1, d), d);
        o[2] = png_to16(png_sample(row, 4 * i + 2, d), d);
        o[3] = png_to16(png_sample(row, 4 * i + 3, d), d);
        break;
    }
}

int plob_png_decode(const uint8_t *data, size_t n, int key, int *width, int *height, uint16_t **rgba, char *err, size_t errlen) {
    /* Adam7 passes: first column and row, column and row steps */
    static const int ax0[7] = {0, 4, 0, 2, 0, 1, 0}, ay0[7] = {0, 0, 4, 0, 2, 0, 1};
    static const int adx[7] = {8, 8, 4, 4, 2, 2, 1}, ady[7] = {8, 8, 8, 4, 4, 2, 2};
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t pos = 8, idat_n = 0, idat_cap = 0, need = 0, off;
    uint8_t *idat = NULL, *raw = NULL;
    uint16_t *out = NULL;
    unsigned w = 0, h = 0, ntrns = 0, i;
    int interlace = 0, rc = -1, npass, p;
    pl_htab *tabs = NULL;
    png_info pi;
    pl_zin z;

    if (width) *width = 0;
    if (height) *height = 0;
    if (rgba) *rgba = NULL;
    if (!rgba) return img_fail(err, errlen, "no output");
    if (!data || n < 8 || memcmp(data, sig, 8) != 0) return img_fail(err, errlen, "not a PNG file");
    memset(&pi, 0, sizeof pi);
    pi.ctype = -1;
    while (pos + 12 <= n) {
        uint32_t len = png_be32(data + pos);
        const uint8_t *type = data + pos + 4, *d = data + pos + 8;
        if (len > n - pos - 12) {
            img_fail(err, errlen, "truncated file (chunk %.4s)", (const char *)type);
            goto done;
        }
        if (!(type[0] & 0x20) && png_crc(type, (size_t)len + 4) != png_be32(d + len)) {
            img_fail(err, errlen, "corrupt file (bad CRC in chunk %.4s)", (const char *)type);
            goto done;
        }
        if (pos == 8) {
            if (memcmp(type, "IHDR", 4) != 0 || len != 13) {
                img_fail(err, errlen, "missing IHDR");
                goto done;
            }
            w = png_be32(d);
            h = png_be32(d + 4);
            pi.depth = d[8];
            pi.ctype = d[9];
            interlace = d[12];
            if (d[10] != 0 || d[11] != 0 || interlace > 1) {
                img_fail(err, errlen, "unknown compression, filter or interlace method");
                goto done;
            }
            switch (pi.ctype) {
            case 0: pi.channels = 1; break;
            case 2: pi.channels = 3; break;
            case 3: pi.channels = 1; break;
            case 4: pi.channels = 2; break;
            case 6: pi.channels = 4; break;
            default: img_fail(err, errlen, "unknown color type %d", pi.ctype); goto done;
            }
            if (!((pi.depth == 8) || (pi.depth == 16 && pi.ctype != 3) ||
                  ((pi.depth == 1 || pi.depth == 2 || pi.depth == 4) && (pi.ctype == 0 || pi.ctype == 3)))) {
                img_fail(err, errlen, "bit depth %d isn't allowed for color type %d", pi.depth, pi.ctype);
                goto done;
            }
            if (w == 0 || h == 0 || w > PL_PNG_MAX_SIDE || h > PL_PNG_MAX_SIDE || (uint64_t)w * h > PL_PNG_MAX_PIXELS) {
                img_fail(err, errlen, "image size %ux%u is out of range", w, h);
                goto done;
            }
        } else if (!memcmp(type, "PLTE", 4)) {
            if (len % 3 || len > 768) {
                img_fail(err, errlen, "bad palette");
                goto done;
            }
            pi.nplte = len / 3;
            for (i = 0; i < pi.nplte; i++) {
                pi.plte[i][0] = png_to16(d[3 * i], 8);
                pi.plte[i][1] = png_to16(d[3 * i + 1], 8);
                pi.plte[i][2] = png_to16(d[3 * i + 2], 8);
                pi.plte[i][3] = 65535;
            }
        } else if (!memcmp(type, "tRNS", 4)) {
            if (pi.ctype == 3) {
                ntrns = len > 256 ? 256 : len;
                for (i = 0; i < ntrns; i++) pi.plte[i][3] = png_to16(d[i], 8);
            } else if (pi.ctype == 0 && len >= 2) {
                pi.key[0] = ((unsigned)d[0] << 8) | d[1];
                pi.have_key = 1;
            } else if (pi.ctype == 2 && len >= 6) {
                pi.key[0] = ((unsigned)d[0] << 8) | d[1];
                pi.key[1] = ((unsigned)d[2] << 8) | d[3];
                pi.key[2] = ((unsigned)d[4] << 8) | d[5];
                pi.have_key = 1;
            }
        } else if (!memcmp(type, "IDAT", 4)) {
            if (idat_n + len > idat_cap) {
                idat_cap = (idat_n + len) * 2 + 4096;
                idat = (uint8_t *)pl_realloc(idat, idat_cap);
            }
            memcpy(idat + idat_n, d, len);
            idat_n += len;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        } else if (!(type[0] & 0x20)) {
            img_fail(err, errlen, "unknown critical chunk %.4s", (const char *)type);
            goto done;
        }
        pos += 12 + (size_t)len;
    }
    if (pi.ctype < 0) {
        img_fail(err, errlen, "missing IHDR");
        goto done;
    }
    if (!idat_n) {
        img_fail(err, errlen, "no image data (IDAT)");
        goto done;
    }
    if (pi.ctype == 3 && !pi.nplte) {
        img_fail(err, errlen, "palette image without a palette (PLTE)");
        goto done;
    }
    if (pi.ctype == 3 && key >= 0 && key < 256) pi.plte[key][3] = 0; /* declared transparent index */

    /* the size of the filtered data: one image, or seven interlace passes */
    npass = interlace ? 7 : 1;
    for (p = 0; p < npass; p++) {
        size_t pw = interlace ? (w > (unsigned)ax0[p] ? (w - (unsigned)ax0[p] + (unsigned)adx[p] - 1) / (unsigned)adx[p] : 0) : w;
        size_t ph = interlace ? (h > (unsigned)ay0[p] ? (h - (unsigned)ay0[p] + (unsigned)ady[p] - 1) / (unsigned)ady[p] : 0) : h;
        if (pw && ph) need += (((size_t)pw * (size_t)pi.channels * (size_t)pi.depth + 7) / 8 + 1) * ph;
    }
    raw = (uint8_t *)pl_realloc(NULL, need);
    tabs = (pl_htab *)pl_realloc(NULL, sizeof(pl_htab) * 2);
    out = (uint16_t *)pl_realloc(NULL, (size_t)w * (size_t)h * 4 * sizeof(uint16_t));
    memset(&z, 0, sizeof z);
    z.p = idat;
    z.end = idat + idat_n;
    z.out = raw;
    z.cap = need;
    if (zin_inflate(&z, &tabs[0], &tabs[1]) != 0) {
        img_fail(err, errlen, "%s", z.err ? z.err : "corrupt compressed data");
        goto done;
    }
    if (z.n != need) {
        img_fail(err, errlen, "image data is %s than the header says", z.n < need ? "shorter" : "longer");
        goto done;
    }
    off = 0;
    for (p = 0; p < npass; p++) {
        size_t pw = interlace ? (w > (unsigned)ax0[p] ? (w - (unsigned)ax0[p] + (unsigned)adx[p] - 1) / (unsigned)adx[p] : 0) : w;
        size_t ph = interlace ? (h > (unsigned)ay0[p] ? (h - (unsigned)ay0[p] + (unsigned)ady[p] - 1) / (unsigned)ady[p] : 0) : h;
        size_t stride = ((size_t)pw * (size_t)pi.channels * (size_t)pi.depth + 7) / 8, y, x;
        size_t x0 = interlace ? (size_t)ax0[p] : 0, y0 = interlace ? (size_t)ay0[p] : 0;
        size_t dx = interlace ? (size_t)adx[p] : 1, dy = interlace ? (size_t)ady[p] : 1;
        if (!pw || !ph) continue;
        if (png_unfilter(raw + off, stride, ph, (pi.channels * pi.depth + 7) / 8) != 0) {
            img_fail(err, errlen, "bad row filter");
            goto done;
        }
        for (y = 0; y < ph; y++) {
            const uint8_t *row = raw + off + y * (stride + 1) + 1;
            for (x = 0; x < pw; x++) png_pixel(&pi, row, x, out + 4 * ((y0 + y * dy) * (size_t)w + x0 + x * dx));
        }
        off += (stride + 1) * ph;
    }
    if (width) *width = (int)w;
    if (height) *height = (int)h;
    *rgba = out;
    out = NULL;
    rc = 0;

done:
    pl_free(idat);
    pl_free(raw);
    pl_free(tabs);
    pl_free(out);
    return rc;
}

void plob_free(void *p) { pl_free(p); }
