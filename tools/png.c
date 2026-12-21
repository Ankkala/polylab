/* png: deterministic PNG writer for the renderer and the tools (8-bit RGB or RGBA, zlib/deflate).
 *
 * Deflate: LZ77 over a 32 KiB window with hash chains and lazy matching, emitted as dynamic
 * Huffman blocks with length-limited canonical codes. Rows are filtered with the filter type that
 * minimizes the sum of absolute signed residuals (ties: lowest type). Everything is integer
 * arithmetic with fixed iteration order, so the bytes are the same on every platform.
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off") /* GCC ignores the standard pragma */
#else
#pragma STDC FP_CONTRACT OFF
#endif
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include "render.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ growable byte buffer */

typedef struct buf {
    uint8_t *p;
    size_t n, cap;
    int err;
} buf;

static int buf_reserve(buf *b, size_t extra) {
    size_t need, cap;
    uint8_t *q;
    if (b->err) return 0;
    need = b->n + extra;
    if (need <= b->cap) return 1;
    cap = b->cap ? b->cap : 4096;
    while (cap < need) cap *= 2;
    q = (uint8_t *)realloc(b->p, cap);
    if (!q) {
        b->err = 1;
        return 0;
    }
    b->p = q;
    b->cap = cap;
    return 1;
}

static void buf_put(buf *b, const void *src, size_t n) {
    if (!buf_reserve(b, n)) return;
    memcpy(b->p + b->n, src, n);
    b->n += n;
}

static void buf_u32be(buf *b, uint32_t v) {
    uint8_t t[4];
    t[0] = (uint8_t)(v >> 24);
    t[1] = (uint8_t)(v >> 16);
    t[2] = (uint8_t)(v >> 8);
    t[3] = (uint8_t)v;
    buf_put(b, t, 4);
}

/* ------------------------------------------------------------------ checksums */

static uint32_t crc_table[256];
static int crc_ready;

static void crc_init(void) {
    uint32_t n, c;
    int k;
    if (crc_ready) return;
    for (n = 0; n < 256; n++) {
        c = n;
        for (k = 0; k < 8; k++) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        crc_table[n] = c;
    }
    crc_ready = 1;
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *p, size_t n) {
    size_t i;
    crc = ~crc;
    for (i = 0; i < n; i++) crc = crc_table[(crc ^ p[i]) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

static uint32_t adler32(const uint8_t *p, size_t n) {
    uint32_t a = 1, b = 0;
    while (n > 0) {
        size_t k = n < 5552 ? n : 5552, i;
        for (i = 0; i < k; i++) {
            a += p[i];
            b += a;
        }
        a %= 65521u;
        b %= 65521u;
        p += k;
        n -= k;
    }
    return (b << 16) | a;
}

/* ------------------------------------------------------------------ bit writer */

typedef struct bitw {
    buf *out;
    uint64_t bits;
    int nbits;
} bitw;

static void bw_put(bitw *w, uint32_t v, int n) { /* n <= 32 */
    w->bits |= (uint64_t)v << w->nbits;
    w->nbits += n;
    if (w->nbits >= 32) {
        uint8_t t[4];
        t[0] = (uint8_t)w->bits;
        t[1] = (uint8_t)(w->bits >> 8);
        t[2] = (uint8_t)(w->bits >> 16);
        t[3] = (uint8_t)(w->bits >> 24);
        buf_put(w->out, t, 4);
        w->bits >>= 32;
        w->nbits -= 32;
    }
}

static void bw_flush(bitw *w) { /* pad to a byte boundary */
    while (w->nbits > 0) {
        uint8_t t = (uint8_t)w->bits;
        buf_put(w->out, &t, 1);
        w->bits >>= 8;
        w->nbits -= 8;
    }
    w->bits = 0;
    w->nbits = 0;
}

/* ------------------------------------------------------------------ Huffman codes */

/* Stable insertion sort of symbol indices by frequency (ties keep symbol order). n <= 286. */
static void sort_by_freq(int *sym, int n, const uint32_t *freq) {
    int i, j;
    for (i = 1; i < n; i++) {
        int s = sym[i];
        j = i - 1;
        while (j >= 0 && freq[sym[j]] > freq[s]) {
            sym[j + 1] = sym[j];
            j--;
        }
        sym[j + 1] = s;
    }
}

/* Code lengths for n symbols with the given frequencies, limited to maxlen bits. Symbols with zero
 * frequency get length 0. At least two symbols always receive a code (a lone used symbol is paired
 * with a dummy) so the code is complete, which every inflater accepts. */
static void huff_lengths(const uint32_t *freq_in, int n, int maxlen, uint8_t *len) {
    uint32_t freq[288];
    int sym[288], m = 0, i;
    uint32_t w[2 * 288];
    int parent[2 * 288], depth[2 * 288];
    int count[33];
    int leaf, node, nnodes;

    for (i = 0; i < n; i++) {
        freq[i] = freq_in[i];
        len[i] = 0;
    }
    for (i = 0; i < n; i++)
        if (freq[i]) sym[m++] = i;
    if (m < 2) { /* force two codes */
        for (i = 0; i < n && m < 2; i++)
            if (!freq[i]) {
                freq[i] = 1;
                sym[m++] = i;
            }
        /* keep sym in increasing symbol order */
        if (m == 2 && sym[0] > sym[1]) {
            int t = sym[0];
            sym[0] = sym[1];
            sym[1] = t;
        }
    }
    sort_by_freq(sym, m, freq);

    /* Two-queue Huffman construction over leaves (sorted) and internal nodes (created in
     * nondecreasing weight order). Node ids: leaves 0..m-1, internal m.. */
    for (i = 0; i < m; i++) w[i] = freq[sym[i]];
    nnodes = m;
    leaf = 0;
    node = m;
    while (nnodes < 2 * m - 1) {
        int pick[2], k;
        for (k = 0; k < 2; k++) {
            if (leaf < m && (node >= nnodes || w[leaf] <= w[node])) pick[k] = leaf++;
            else pick[k] = node++;
        }
        w[nnodes] = w[pick[0]] + w[pick[1]];
        parent[pick[0]] = nnodes;
        parent[pick[1]] = nnodes;
        nnodes++;
    }
    depth[nnodes - 1] = 0;
    for (i = nnodes - 2; i >= 0; i--) depth[i] = depth[parent[i]] + 1;

    /* Count leaves per depth, enforce the length limit (Kraft-sum repair), then hand lengths out:
     * shortest codes to the most frequent symbols. */
    for (i = 0; i <= 32; i++) count[i] = 0;
    for (i = 0; i < m; i++) count[depth[i] > 32 ? 32 : depth[i]]++;
    {
        uint32_t total = 0;
        for (i = maxlen + 1; i <= 32; i++) {
            count[maxlen] += count[i];
            count[i] = 0;
        }
        for (i = maxlen; i > 0; i--) total += (uint32_t)count[i] << (maxlen - i);
        while (total > (1u << maxlen)) {
            count[maxlen]--;
            for (i = maxlen - 1; i > 0; i--)
                if (count[i]) {
                    count[i]--;
                    count[i + 1] += 2;
                    break;
                }
            total--;
        }
    }
    {
        int j = m, l;
        for (l = 1; l <= maxlen; l++) {
            int c;
            for (c = count[l]; c > 0; c--) len[sym[--j]] = (uint8_t)l;
        }
    }
}

/* Canonical codes, bit-reversed for LSB-first output. */
static void huff_codes(const uint8_t *len, int n, uint16_t *code) {
    int bl_count[16] = {0}, next[16], i, l;
    int c = 0;
    for (i = 0; i < n; i++) bl_count[len[i]]++;
    bl_count[0] = 0;
    for (l = 1; l < 16; l++) {
        c = (c + bl_count[l - 1]) << 1;
        next[l] = c;
    }
    for (i = 0; i < n; i++) {
        int L = len[i];
        if (L) {
            int v = next[L]++, r = 0, k;
            for (k = 0; k < L; k++) {
                r = (r << 1) | (v & 1);
                v >>= 1;
            }
            code[i] = (uint16_t)r;
        } else {
            code[i] = 0;
        }
    }
}

/* ------------------------------------------------------------------ deflate tables */

static const uint16_t len_base[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                      31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
static const uint8_t len_extra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                      2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
static const uint16_t dist_base[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,
                                       33,  49,  65,  97,  129, 193,  257,  385,  513,  769,
                                       1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
static const uint8_t dist_extra[30] = {0, 0, 0, 0, 1, 1, 2, 2,  3,  3,  4,  4,  5,  5,  6,
                                       6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
static const uint8_t clen_order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};

static uint8_t len_code[259];  /* match length -> code index 0..28 */
static uint8_t dist_code_lo[257]; /* distance-1 < 256 -> code */
static uint8_t dist_code_hi[256]; /* (distance-1) >> 7 -> code, for distance > 256 */
static int tables_ready;

static void tables_init(void) {
    int c, l, d;
    if (tables_ready) return;
    for (c = 0; c < 29; c++)
        for (l = len_base[c]; l < len_base[c] + (1 << len_extra[c]) && l <= 258; l++) len_code[l] = (uint8_t)c;
    len_code[258] = 28;
    for (c = 0; c < 30; c++)
        for (d = dist_base[c]; d < dist_base[c] + (1 << dist_extra[c]) && d <= 32768; d++) {
            if (d <= 256) dist_code_lo[d - 1] = (uint8_t)c;
            else dist_code_hi[(d - 1) >> 7] = (uint8_t)c;
        }
    tables_ready = 1;
}

static int dcode(int dist) { return dist <= 256 ? dist_code_lo[dist - 1] : dist_code_hi[(dist - 1) >> 7]; }

/* ------------------------------------------------------------------ block writer */

#define BLOCK_SYMS 32768

typedef struct deflater {
    bitw bw;
    uint16_t lit[BLOCK_SYMS];  /* literal byte or match length (when dist != 0) */
    uint16_t dist[BLOCK_SYMS]; /* 0 for literals */
    int nsym;
} deflater;

static void write_block(deflater *z, int last) {
    uint32_t lfreq[286], dfreq[30], cfreq[19];
    uint8_t llen[286], dlen[30], clen[19];
    uint16_t lcode[286], dcodes[30], ccode[19];
    uint8_t all[286 + 30];
    uint8_t rle_sym[286 + 30];
    uint8_t rle_ext[286 + 30];
    int nrle = 0, hlit, hdist, hclen, i, nall;
    bitw *w = &z->bw;

    memset(lfreq, 0, sizeof lfreq);
    memset(dfreq, 0, sizeof dfreq);
    memset(cfreq, 0, sizeof cfreq);
    for (i = 0; i < z->nsym; i++) {
        if (z->dist[i] == 0) lfreq[z->lit[i]]++;
        else {
            lfreq[257 + len_code[z->lit[i]]]++;
            dfreq[dcode(z->dist[i])]++;
        }
    }
    lfreq[256] = 1;
    huff_lengths(lfreq, 286, 15, llen);
    huff_lengths(dfreq, 30, 15, dlen);
    huff_codes(llen, 286, lcode);
    huff_codes(dlen, 30, dcodes);

    hlit = 286;
    while (hlit > 257 && llen[hlit - 1] == 0) hlit--;
    hdist = 30;
    while (hdist > 1 && dlen[hdist - 1] == 0) hdist--;
    nall = 0;
    for (i = 0; i < hlit; i++) all[nall++] = llen[i];
    for (i = 0; i < hdist; i++) all[nall++] = dlen[i];

    /* Run-length encode the code lengths (16 = repeat previous, 17/18 = runs of zeros). */
    i = 0;
    while (i < nall) {
        int v = all[i], run = 1;
        while (i + run < nall && all[i + run] == v) run++;
        if (v == 0 && run >= 3) {
            int r = run;
            while (r >= 3) {
                int k = r > 138 ? 138 : r;
                if (k >= 11) {
                    rle_sym[nrle] = 18;
                    rle_ext[nrle++] = (uint8_t)(k - 11);
                } else {
                    rle_sym[nrle] = 17;
                    rle_ext[nrle++] = (uint8_t)(k - 3);
                }
                r -= k;
            }
            while (r-- > 0) {
                rle_sym[nrle] = 0;
                rle_ext[nrle++] = 0;
            }
        } else if (v != 0 && run >= 4) {
            int r = run - 1;
            rle_sym[nrle] = (uint8_t)v;
            rle_ext[nrle++] = 0;
            while (r >= 3) {
                int k = r > 6 ? 6 : r;
                rle_sym[nrle] = 16;
                rle_ext[nrle++] = (uint8_t)(k - 3);
                r -= k;
            }
            while (r-- > 0) {
                rle_sym[nrle] = (uint8_t)v;
                rle_ext[nrle++] = 0;
            }
        } else {
            int k;
            for (k = 0; k < run; k++) {
                rle_sym[nrle] = (uint8_t)v;
                rle_ext[nrle++] = 0;
            }
        }
        i += run;
    }
    for (i = 0; i < nrle; i++) cfreq[rle_sym[i]]++;
    huff_lengths(cfreq, 19, 7, clen);
    huff_codes(clen, 19, ccode);
    hclen = 19;
    while (hclen > 4 && clen[clen_order[hclen - 1]] == 0) hclen--;

    bw_put(w, last ? 1u : 0u, 1);
    bw_put(w, 2, 2); /* dynamic Huffman */
    bw_put(w, (uint32_t)(hlit - 257), 5);
    bw_put(w, (uint32_t)(hdist - 1), 5);
    bw_put(w, (uint32_t)(hclen - 4), 4);
    for (i = 0; i < hclen; i++) bw_put(w, clen[clen_order[i]], 3);
    for (i = 0; i < nrle; i++) {
        int s = rle_sym[i];
        bw_put(w, ccode[s], clen[s]);
        if (s == 16) bw_put(w, rle_ext[i], 2);
        else if (s == 17) bw_put(w, rle_ext[i], 3);
        else if (s == 18) bw_put(w, rle_ext[i], 7);
    }
    for (i = 0; i < z->nsym; i++) {
        if (z->dist[i] == 0) {
            int s = z->lit[i];
            bw_put(w, lcode[s], llen[s]);
        } else {
            int L = z->lit[i], D = z->dist[i];
            int lc = len_code[L], dc = dcode(D);
            bw_put(w, lcode[257 + lc], llen[257 + lc]);
            if (len_extra[lc]) bw_put(w, (uint32_t)(L - len_base[lc]), len_extra[lc]);
            bw_put(w, dcodes[dc], dlen[dc]);
            if (dist_extra[dc]) bw_put(w, (uint32_t)(D - dist_base[dc]), dist_extra[dc]);
        }
    }
    bw_put(w, lcode[256], llen[256]);
    z->nsym = 0;
}

static void emit_lit(deflater *z, int c) {
    z->lit[z->nsym] = (uint16_t)c;
    z->dist[z->nsym] = 0;
    if (++z->nsym == BLOCK_SYMS) write_block(z, 0);
}

static void emit_match(deflater *z, int len, int dist) {
    z->lit[z->nsym] = (uint16_t)len;
    z->dist[z->nsym] = (uint16_t)dist;
    if (++z->nsym == BLOCK_SYMS) write_block(z, 0);
}

/* ------------------------------------------------------------------ LZ77 */

#define WSIZE 32768
#define WMASK (WSIZE - 1)
#define HBITS 15
#define HSIZE (1 << HBITS)
#define MAX_CHAIN 64
#define NICE_LEN 160
#define LAZY_LEN 32
#define MAX_MATCH 258
#define MAX_DIST (WSIZE - 262)

static uint32_t hash3(const uint8_t *p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    return (v * 2654435761u) >> (32 - HBITS);
}

typedef struct lz {
    int32_t head[HSIZE];
    int32_t prev[WSIZE];
} lz;

static void lz_insert(lz *s, const uint8_t *data, size_t n, size_t pos) {
    uint32_t h;
    if (pos + 3 > n) return;
    h = hash3(data + pos);
    s->prev[pos & WMASK] = s->head[h];
    s->head[h] = (int32_t)pos;
}

/* Longest match for data[pos..] among earlier positions (pos itself already inserted). */
static int lz_match(const lz *s, const uint8_t *data, size_t n, size_t pos, int *best_dist) {
    int32_t cand;
    int chain = MAX_CHAIN, best = 0;
    size_t maxlen = n - pos;
    const uint8_t *cur = data + pos;
    if (maxlen > MAX_MATCH) maxlen = MAX_MATCH;
    if (maxlen < 3) return 0;
    cand = s->prev[pos & WMASK];
    while (cand >= 0 && chain-- > 0) {
        size_t d = pos - (size_t)cand;
        const uint8_t *c = data + cand;
        if (d > MAX_DIST) break;
        if (c[best] == cur[best] && c[0] == cur[0] && c[1] == cur[1]) {
            size_t l = 2;
            while (l < maxlen && c[l] == cur[l]) l++;
            if ((int)l > best) {
                best = (int)l;
                *best_dist = (int)d;
                if (l >= NICE_LEN || l == maxlen) break;
            }
        }
        {
            int32_t nx = s->prev[cand & WMASK];
            if (nx >= cand) break;
            cand = nx;
        }
    }
    return best >= 3 ? best : 0;
}

static int deflate_zlib(const uint8_t *data, size_t n, buf *out) {
    lz *s = (lz *)malloc(sizeof(lz));
    deflater *z = (deflater *)malloc(sizeof(deflater));
    size_t pos;
    int prev_len = 0, prev_dist = 0, have_prev = 0;
    uint8_t hdr[2] = {0x78, 0xDA};

    if (!s || !z) {
        free(s);
        free(z);
        return -1;
    }
    tables_init();
    for (pos = 0; pos < HSIZE; pos++) s->head[pos] = -1;
    for (pos = 0; pos < WSIZE; pos++) s->prev[pos] = -1;
    z->bw.out = out;
    z->bw.bits = 0;
    z->bw.nbits = 0;
    z->nsym = 0;
    buf_put(out, hdr, 2);

    /* Lazy matching: a match found at pos-1 is emitted only if pos does not start a longer one. */
    pos = 0;
    while (pos < n) {
        int cur_len = 0, cur_dist = 0;
        lz_insert(s, data, n, pos);
        if (!have_prev || prev_len < LAZY_LEN) cur_len = lz_match(s, data, n, pos, &cur_dist);
        if (have_prev && prev_len >= 3 && cur_len <= prev_len) {
            /* emit the match that started at pos-1; positions up to its end go into the hash */
            size_t end = pos - 1 + (size_t)prev_len, p;
            emit_match(z, prev_len, prev_dist);
            for (p = pos + 1; p < end; p++) lz_insert(s, data, n, p);
            pos = end;
            have_prev = 0;
            prev_len = 0;
            continue;
        }
        if (have_prev) emit_lit(z, data[pos - 1]);
        have_prev = 1;
        prev_len = cur_len;
        prev_dist = cur_dist;
        pos++;
    }
    if (have_prev) {
        if (prev_len >= 3) emit_match(z, prev_len, prev_dist); /* cannot happen past the end, kept for safety */
        else emit_lit(z, data[n - 1]);
    }
    write_block(z, 1);
    bw_flush(&z->bw);
    buf_u32be(out, adler32(data, n));
    free(s);
    free(z);
    return out->err ? -1 : 0;
}

/* ------------------------------------------------------------------ PNG */

static int paeth(int a, int b, int c) {
    int p = a + b - c;
    int pa = p > a ? p - a : a - p;
    int pb = p > b ? p - b : b - p;
    int pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

static void chunk(buf *b, const char *type, const uint8_t *data, size_t n) {
    uint32_t crc;
    buf_u32be(b, (uint32_t)n);
    buf_put(b, type, 4);
    if (n) buf_put(b, data, n);
    crc = crc32_update(0, (const uint8_t *)type, 4);
    crc = crc32_update(crc, data, n);
    buf_u32be(b, crc);
}

/* 8-bit RGB (ch 3) or RGBA (ch 4) pixels, rows top to bottom. */
/* px: rows of w * ch samples, 1 byte each, or 2 (big-endian) when bits is 16; ch 1 gray, 2 gray +
 * alpha, 3 RGB, 4 RGBA */
static int encode_px_bits(const uint8_t *px, int w, int h, int ch, int bits, uint8_t **out, size_t *out_len) {
    static const uint8_t sig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    size_t stride, y, x, bpp = (size_t)ch * (bits == 16 ? 2 : 1);
    uint8_t *filt = NULL, *cand = NULL;
    buf z = {0}, png = {0};
    uint8_t ihdr[13];
    int f;

    if (!px || w <= 0 || h <= 0 || !out || !out_len || ch < 1 || ch > 4 || (bits != 8 && bits != 16)) return -1;
    *out = NULL;
    *out_len = 0;
    crc_init();
    stride = (size_t)w * bpp;
    (void)0;
    filt = (uint8_t *)malloc((stride + 1) * (size_t)h);
    cand = (uint8_t *)malloc(stride * 5);
    if (!filt || !cand) goto fail;

    for (y = 0; y < (size_t)h; y++) {
        const uint8_t *row = px + y * stride;
        const uint8_t *up = y ? row - stride : NULL;
        uint32_t best_cost = 0xFFFFFFFFu;
        int best = 0;
        for (f = 0; f < 5; f++) {
            uint8_t *o = cand + (size_t)f * stride;
            uint32_t cost = 0;
            switch (f) {
            case 0: memcpy(o, row, stride); break;
            case 1:
                for (x = 0; x < stride; x++) o[x] = (uint8_t)(row[x] - (x >= bpp ? row[x - bpp] : 0));
                break;
            case 2:
                for (x = 0; x < stride; x++) o[x] = (uint8_t)(row[x] - (up ? up[x] : 0));
                break;
            case 3:
                for (x = 0; x < stride; x++) {
                    int a = x >= bpp ? row[x - bpp] : 0, b = up ? up[x] : 0;
                    o[x] = (uint8_t)(row[x] - ((a + b) >> 1));
                }
                break;
            default:
                for (x = 0; x < stride; x++) {
                    int a = x >= bpp ? row[x - bpp] : 0, b = up ? up[x] : 0, c = (up && x >= bpp) ? up[x - bpp] : 0;
                    o[x] = (uint8_t)(row[x] - paeth(a, b, c));
                }
                break;
            }
            for (x = 0; x < stride; x++) cost += o[x] < 128 ? o[x] : 256u - o[x];
            if (cost < best_cost) {
                best_cost = cost;
                best = f;
            }
        }
        filt[y * (stride + 1)] = (uint8_t)best;
        memcpy(filt + y * (stride + 1) + 1, cand + (size_t)best * stride, stride);
    }
    free(cand);
    cand = NULL;

    if (deflate_zlib(filt, (stride + 1) * (size_t)h, &z) != 0) goto fail;
    free(filt);
    filt = NULL;

    ihdr[0] = (uint8_t)(w >> 24);
    ihdr[1] = (uint8_t)(w >> 16);
    ihdr[2] = (uint8_t)(w >> 8);
    ihdr[3] = (uint8_t)w;
    ihdr[4] = (uint8_t)(h >> 24);
    ihdr[5] = (uint8_t)(h >> 16);
    ihdr[6] = (uint8_t)(h >> 8);
    ihdr[7] = (uint8_t)h;
    ihdr[8] = (uint8_t)bits;
    ihdr[9] = ch == 4 ? 6 : ch == 3 ? 2 : ch == 2 ? 4 : 0; /* RGBA, RGB, gray + alpha, gray */
    ihdr[10] = 0; /* deflate */
    ihdr[11] = 0; /* adaptive filtering */
    ihdr[12] = 0; /* no interlace */
    buf_put(&png, sig, 8);
    chunk(&png, "IHDR", ihdr, 13);
    chunk(&png, "IDAT", z.p, z.n);
    chunk(&png, "IEND", NULL, 0);
    free(z.p);
    if (png.err) {
        free(png.p);
        return -1;
    }
    *out = png.p;
    *out_len = png.n;
    return 0;

fail:
    free(filt);
    free(cand);
    free(z.p);
    free(png.p);
    return -1;
}

static int encode_px(const uint8_t *px, int w, int h, int ch, uint8_t **out, size_t *out_len) {
    return encode_px_bits(px, w, h, ch, 8, out, out_len);
}

int rn_png_encode_px(const uint8_t *px, int w, int h, int channels, int bits, uint8_t **out, size_t *out_len) {
    return encode_px_bits(px, w, h, channels, bits, out, out_len);
}

int rn_png_encode(const rn_image *img, uint8_t **out, size_t *out_len) {
    if (!img) return -1;
    return encode_px(img->rgb, img->w, img->h, 3, out, out_len);
}

int rn_png_encode_rgba(const rn_rgba *img, uint8_t **out, size_t *out_len) {
    if (!img) return -1;
    return encode_px(img->rgba, img->w, img->h, 4, out, out_len);
}

static int write_bytes(const char *path, uint8_t *data, size_t n) {
    FILE *f;
    int ok;
    f = fopen(path, "wb");
    if (!f) {
        free(data);
        return -1;
    }
    ok = fwrite(data, 1, n, f) == n;
    if (fclose(f) != 0) ok = 0;
    free(data);
    return ok ? 0 : -1;
}

int rn_png_write(const char *path, const rn_image *img) {
    uint8_t *data;
    size_t n;
    if (rn_png_encode(img, &data, &n) != 0) return -1;
    return write_bytes(path, data, n);
}

int rn_png_write_px(const char *path, const uint8_t *px, int w, int h, int channels, int bits) {
    uint8_t *data;
    size_t n;
    if (encode_px_bits(px, w, h, channels, bits, &data, &n) != 0) return -1;
    return write_bytes(path, data, n);
}

int rn_png_write_rgba(const char *path, const rn_rgba *img) {
    uint8_t *data;
    size_t n;
    if (rn_png_encode_rgba(img, &data, &n) != 0) return -1;
    return write_bytes(path, data, n);
}
