/* Documents, snapshots, the background worker and the snapshot cache.
 *
 * The main thread never runs the engine. A worker thread loads the file, runs it once in full
 * (for the diagnostics of every step) and then runs whatever steps the main thread asks for,
 * turning each result into a render-ready snapshot. Running to step k always starts from the
 * beginning (plob_run(p, k)), so results are cached per step and requests are coalesced: the
 * worker only ever works on the newest list of wanted steps.
 *
 * Ownership: a document is built by the worker and handed to the main thread, which frees it
 * once a newer document has replaced it. The worker only ever reads the newest document's
 * program, so the main thread never frees one the worker is using. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "studio.h"

#include "paths.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#define CACHE_BUDGET ((size_t)384 << 20) /* bytes of cached snapshots */
#define MAX_JOBS 48
#define MAX_DONE 64
#define POLL_INTERVAL 0.25

/* ------------------------------------------------------------------ small helpers */

static char *sndup(const char *s, size_t n) {
    char *o = (char *)malloc(n + 1);
    if (!o) abort();
    memcpy(o, s, n);
    o[n] = 0;
    return o;
}

static char *sdup(const char *s) { return s ? sndup(s, strlen(s)) : NULL; }

static void *xcalloc(size_t n, size_t size) {
    void *p = calloc(n ? n : 1, size ? size : 1);
    if (!p) abort();
    return p;
}

static double now_seconds(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

static char *read_file(const char *path, size_t *len, int *err) {
    FILE *f = fopen(path, "rb");
    long n;
    char *buf;
    *err = 0;
    if (!f) {
        *err = errno;
        return NULL;
    }
    if (fseek(f, 0, SEEK_END) != 0 || (n = ftell(f)) < 0 || fseek(f, 0, SEEK_SET) != 0) {
        *err = errno;
        fclose(f);
        return NULL;
    }
    buf = (char *)malloc((size_t)n + 1);
    if (!buf) abort();
    *len = fread(buf, 1, (size_t)n, f);
    buf[*len] = 0;
    fclose(f);
    return buf;
}

typedef struct file_stamp {
    long long sec, nsec, size;
} file_stamp;

static int stamp_file(const char *path, file_stamp *st) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
#if defined(__APPLE__)
    st->sec = (long long)sb.st_mtimespec.tv_sec;
    st->nsec = (long long)sb.st_mtimespec.tv_nsec;
#else
    st->sec = (long long)sb.st_mtim.tv_sec;
    st->nsec = (long long)sb.st_mtim.tv_nsec;
#endif
    st->size = (long long)sb.st_size;
    return 1;
}

/* ------------------------------------------------------------------ diagnostics */

static void diag_copy(sdiag *o, const plob_diag *d) {
    o->severity = d->severity;
    o->code = sdup(d->code ? d->code : "");
    o->message = sdup(d->message ? d->message : "");
    o->line = d->line;
    o->col = d->col;
    o->step = d->step;
    o->transient = d->transient;
    o->has_at = d->has_at;
    o->at[0] = (float)d->at[0];
    o->at[1] = (float)d->at[1];
    o->at[2] = (float)d->at[2];
}

static void diags_free(sdiag *d, int n) {
    int i;
    if (!d) return;
    for (i = 0; i < n; i++) {
        free(d[i].code);
        free(d[i].message);
    }
    free(d);
}

/* ------------------------------------------------------------------ documents */

const char *doc_line(const sdoc *d, int line, int *len) {
    const char *s;
    int n;
    if (!d || line < 1 || line > d->nlines) return NULL;
    s = d->text + d->line_start[line - 1];
    n = d->line_start[line] - d->line_start[line - 1];
    while (n > 0 && (s[n - 1] == '\n' || s[n - 1] == '\r')) n--;
    *len = n;
    return s;
}

int doc_default_step(const sdoc *d) {
    if (!d || d->nsteps == 0) return 0;
    if (d->fail_step) return d->last_ok > 0 ? d->last_ok : 1;
    return d->nsteps;
}

int doc_effective_step(const sdoc *d, int step) {
    if (!d) return 0;
    if (step < 0) step = 0;
    if (step > d->nsteps) step = d->nsteps;
    if (d->fail_step && step >= d->fail_step) step = d->last_ok;
    return step;
}

/* 0 blank, 1 comment only, 2 code */
static int line_kind(const sdoc *d, int l) {
    int n, i = 0;
    const char *s = doc_line(d, l, &n);
    if (!s) return 0;
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (i == n) return 0;
    return s[i] == '#' ? 1 : 2;
}

/* The comment block that describes a step: walking up through its paragraph (no blank line in
 * between), the nearest run of comment-only lines. */
static void find_comment(const sdoc *d, int line, int *first, int *last) {
    int l = line - 1;
    *first = *last = 0;
    while (l >= 1) {
        int k = line_kind(d, l);
        if (k == 0) return;
        if (k == 1) {
            *last = l;
            while (l > 1 && line_kind(d, l - 1) == 1) l--;
            *first = l;
            return;
        }
        l--;
    }
}

/* Where the comment after a line's code starts, a '#' outside a string, or -1. */
static int trailing_comment(const char *s, int from, int n) {
    int j, q = 0;
    for (j = from; j < n; j++) {
        if (q) {
            if (s[j] == q) q = 0;
        } else if (s[j] == '\'' || s[j] == '"') {
            q = s[j];
        } else if (s[j] == '#') {
            return j;
        }
    }
    return -1;
}

/* What a step's row shows of its arguments: the rest of its first line, from i on, and those after it as
 * one, up to what fits a wide row anyhow. */
static char *step_args(const sdoc *d, const srow *row, int i) {
    char buf[400];
    size_t len = 0;
    int l;
    for (l = row->line; l <= row->end_line && len < sizeof buf - 1; l++) {
        int n, a, b;
        const char *s = doc_line(d, l, &n);
        if (!s) break;
        a = l == row->line ? i : 0;
        b = trailing_comment(s, a, n);
        if (b < 0) b = n;
        while (a < b && (s[a] == ' ' || s[a] == '\t')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
        if (a == b) continue;
        if (len && !strchr("[({", buf[len - 1]) && !strchr("])}", s[a])) buf[len++] = ' ';
        while (a < b && len < sizeof buf - 1) buf[len++] = s[a++];
    }
    return sndup(buf, len);
}

static void build_row(sdoc *d, srow *row, const plob_step_info *si) {
    int n, i = 0, hash;
    const char *s;
    size_t oplen = si->op ? strlen(si->op) : 0;
    row->line = si->line;
    row->end_line = si->end_line > si->line ? si->end_line : si->line;
    row->op = sdup(si->op ? si->op : "?");
    row->severity = -1;
    s = doc_line(d, si->line, &n);
    if (!s) {
        row->args = sdup("");
        return;
    }
    while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
    if (oplen && (size_t)(n - i) >= oplen && !strncmp(s + i, si->op, oplen)) i += (int)oplen;
    hash = trailing_comment(s, i, n);
    row->args = step_args(d, row, i);
    if (hash >= 0) {
        int a = hash + 1, b = n;
        while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '#')) a++;
        while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t')) b--;
        if (b > a) row->note = sndup(s + a, (size_t)(b - a));
    }
    find_comment(d, si->line, &row->comment_first, &row->comment_last);
}

static void doc_free(sdoc *d) {
    int i;
    if (!d) return;
    for (i = 0; i < d->nsteps; i++) {
        free(d->rows[i].op);
        free(d->rows[i].args);
        free(d->rows[i].note);
    }
    free(d->rows);
    diags_free(d->diags, d->ndiags);
    plob_program_free(d->prog);
    free(d->line_start);
    free(d->text);
    free(d->path);
    free(d);
}

/* Takes ownership of text and p. */
static sdoc *doc_build(const char *path, char *text, size_t len, plob_program *p, plob_result *r, double secs, int gen) {
    sdoc *d = (sdoc *)xcalloc(1, sizeof *d);
    int i, k, nl = 1;
    int *hard;
    d->gen = gen;
    d->path = sdup(path);
    d->text = text;
    d->len = len;
    d->prog = p;
    for (i = 0; i < (int)len; i++)
        if (text[i] == '\n') nl++;
    d->line_start = (int *)xcalloc((size_t)nl + 1, sizeof(int));
    for (i = 0, k = 0; i < (int)len; i++)
        if (text[i] == '\n') d->line_start[++k] = i + 1;
    d->nlines = nl;
    d->line_start[nl] = (int)len;

    d->nsteps = plob_program_step_count(p);
    d->rows = (srow *)xcalloc((size_t)d->nsteps + 1, sizeof(srow));
    for (k = 1; k <= d->nsteps; k++) {
        plob_step_info si = plob_program_step(p, k);
        build_row(d, &d->rows[k - 1], &si);
    }

    d->ndiags = plob_result_diag_count(r);
    d->diags = (sdiag *)xcalloc((size_t)d->ndiags + 1, sizeof(sdiag));
    hard = (int *)xcalloc((size_t)d->nsteps + 1, sizeof(int));
    for (i = 0; i < d->ndiags; i++) {
        const plob_diag *pd = plob_result_diag(r, i);
        diag_copy(&d->diags[i], pd);
        if (pd->step >= 1 && pd->step <= d->nsteps && pd->severity >= PLOB_WARNING) {
            srow *row = &d->rows[pd->step - 1];
            if ((int)pd->severity > row->severity) row->severity = (int)pd->severity;
            if (pd->severity == PLOB_ERROR || !pd->transient) hard[pd->step - 1] = 1;
        }
    }
    for (k = 0; k < d->nsteps; k++) d->rows[k].transient = d->rows[k].severity == PLOB_WARNING && !hard[k];
    free(hard);

    d->last_ok = plob_result_steps_run(r);
    d->fail_step = d->last_ok < d->nsteps ? d->last_ok + 1 : 0;
    d->ok = plob_result_ok(r);
    d->run_seconds = secs;
    return d;
}

/* ------------------------------------------------------------------ snapshots */

typedef struct fbuf {
    float *v;
    int n, cap; /* floats */
} fbuf;

static void fb_push(fbuf *b, const double *p) {
    if (b->n + 3 > b->cap) {
        b->cap = b->cap ? b->cap * 2 : 192;
        b->v = (float *)realloc(b->v, sizeof(float) * (size_t)b->cap);
        if (!b->v) abort();
    }
    b->v[b->n++] = (float)p[0];
    b->v[b->n++] = (float)p[1];
    b->v[b->n++] = (float)p[2];
}

typedef struct ekeys {
    uint64_t *k;
    int n, cap;
} ekeys;

static void ek_push(ekeys *e, int a, int b) {
    if (a > b) {
        int t = a;
        a = b;
        b = t;
    }
    if (e->n == e->cap) {
        e->cap = e->cap ? e->cap * 2 : 256;
        e->k = (uint64_t *)realloc(e->k, sizeof(uint64_t) * (size_t)e->cap);
        if (!e->k) abort();
    }
    e->k[e->n++] = ((uint64_t)(uint32_t)a << 32) | (uint32_t)b;
}

static int cmp_u64(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
    return x < y ? -1 : x > y;
}

static void ek_unique(ekeys *e) {
    int i, o = 0;
    if (e->n < 2) return;
    qsort(e->k, (size_t)e->n, sizeof(uint64_t), cmp_u64);
    for (i = 0; i < e->n; i++)
        if (!o || e->k[i] != e->k[o - 1]) e->k[o++] = e->k[i];
    e->n = o;
}

static int ek_has(const ekeys *e, uint64_t key) {
    int lo = 0, hi = e->n - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (e->k[mid] == key) return 1;
        if (e->k[mid] < key) lo = mid + 1;
        else hi = mid - 1;
    }
    return 0;
}

/* Segments (two points each) of the edges in e, skipping those in 'except'. */
static float *ek_segments(const ekeys *e, const ekeys *except, const double *pos, int nverts, int *count) {
    float *out = (float *)xcalloc((size_t)e->n * 6 + 1, sizeof(float));
    int i, n = 0;
    for (i = 0; i < e->n; i++) {
        int a = (int)(e->k[i] >> 32), b = (int)(e->k[i] & 0xffffffffu), c;
        if (except && ek_has(except, e->k[i])) continue;
        if (a < 0 || b < 0 || a >= nverts || b >= nverts) continue;
        for (c = 0; c < 3; c++) {
            out[6 * n + c] = (float)pos[3 * a + c];
            out[6 * n + 3 + c] = (float)pos[3 * b + c];
        }
        n++;
    }
    *count = n;
    return out;
}

static float srgb_from_linear(double c) {
    if (c <= 0) return 0;
    if (c >= 1) return 1;
    return c <= 0.0031308 ? (float)(12.92 * c) : (float)(1.055 * pow(c, 1.0 / 2.4) - 0.055);
}

/* Base color of a material: its defined color, else a soft color by index (0 'default' gray).
 * The palette is the one the plob CLI renderer uses. */
static Color material_color(const plob_result *r, int i) {
    static const uint32_t pal[] = {0xc9a27e, 0x8fa9c4, 0x9cbf8a, 0xd7c27a, 0xb79ac8, 0x86c1bd,
                                   0xd99a8e, 0xa7a28f, 0x7f97b8, 0xc4b5a0, 0x9fb7a3, 0xcfa6b9};
    plob_material mt = plob_result_material(r, i);
    Color c;
    if (mt.defined) {
        c.r = (unsigned char)(srgb_from_linear(mt.color[0]) * 255.0f + 0.5f);
        c.g = (unsigned char)(srgb_from_linear(mt.color[1]) * 255.0f + 0.5f);
        c.b = (unsigned char)(srgb_from_linear(mt.color[2]) * 255.0f + 0.5f);
    } else {
        uint32_t v = i <= 0 ? 0xbfc3c8 : pal[(i - 1) % (int)(sizeof pal / sizeof pal[0])];
        c.r = (unsigned char)(v >> 16);
        c.g = (unsigned char)(v >> 8);
        c.b = (unsigned char)v;
    }
    c.a = 255;
    return c;
}

static void bounds_add(float *mn, float *mx, int *has, const double *p) {
    int c;
    for (c = 0; c < 3; c++) {
        float v = (float)p[c];
        if (!*has || v < mn[c]) mn[c] = v;
        if (!*has || v > mx[c]) mx[c] = v;
    }
    *has = 1;
}

static void snapshot_free(snapshot *s) {
    int i, k;
    if (!s) return;
    free(s->tpos);
    free(s->tnrm);
    free(s->tsel);
    free(s->tuv);
    for (i = 1; i < s->nuvl && s->tuvl; i++) free(s->tuvl[i]);
    free(s->tuvl);
    free(s->tcol);
    free(s->groups);
    for (i = 0; i < s->ntex; i++) {
        for (k = 0; k < s->texs[i].nframes; k++) free(s->texs[i].frames[k].path);
        free(s->texs[i].frames);
    }
    free(s->texs);
    free(s->ghost_tpos);
    free(s->ghost_tnrm);
    free(s->ghost_edge);
    free(s->sel_tpos);
    free(s->sel_tnrm);
    free(s->edge);
    free(s->wire);
    free(s->loose);
    free(s->sel_edge);
    free(s->sel_fedge);
    free(s->sel_vert);
    free(s->diag_edge);
    free(s->diag_vert);
    free(s->diag_tpos);
    free(s->markers);
    free(s);
}

void snapshot_retain(snapshot *s) {
    if (s) s->refs++;
}

void snapshot_release(snapshot *s) {
    if (s && --s->refs <= 0) snapshot_free(s);
}

/* A material's alpha mode: STEX_OPAQUE, STEX_CUTOUT, STEX_BLEND or STEX_ADD. */
static int alpha_mode(const plob_material *mt) {
    if (mt->alpha && !strcmp(mt->alpha, "cutout")) return STEX_CUTOUT;
    if (mt->alpha && !strcmp(mt->alpha, "blend")) return STEX_BLEND;
    if (mt->alpha && !strcmp(mt->alpha, "add")) return STEX_ADD;
    return STEX_OPAQUE;
}

/* Where a texture's image is: e's name, file, path, key and size. */
static void texture_where(plob_result *r, int ti, const char *path, stex *e) {
    plob_texture tx = plob_result_texture(r, ti);
    snprintf(e->name, sizeof e->name, "%s", tx.name ? tx.name : "");
    e->baked = tx.baked || !tx.file;
    snprintf(e->file, sizeof e->file, "%s", e->baked || !tx.file ? "" : tx.file);
    if (e->baked && tx.origin) baked_texture_path(tx.origin, NULL, tx.origin_name, e->path, sizeof e->path);
    else if (e->baked) baked_texture_path(path ? path : "", NULL, e->name, e->path, sizeof e->path);
    else texture_file_path(tx.origin ? tx.origin : path ? path : "", tx.file, e->path, sizeof e->path);
    e->key = tx.key;
    e->w = tx.width;
    e->h = tx.height;
}

/* An animated material's entry: its scroll or frames, with the frames' textures. */
static void texture_anim(plob_result *r, const plob_material *mt, const char *path, stex *e) {
    int k;
    double at = 0;
    e->anim = mt->animation;
    e->scroll[0] = mt->scroll[0];
    e->scroll[1] = mt->scroll[1];
    if (mt->animation != PLOB_ANIM_FRAMES) return;
    e->frames = (sframe *)xcalloc((size_t)mt->nframes, sizeof(sframe));
    e->nframes = mt->nframes;
    for (k = 0; k < mt->nframes; k++) {
        sframe *f = &e->frames[k];
        f->start = at;
        at += mt->frames[k].duration;
        memcpy(f->m, mt->frames[k].matrix, sizeof f->m);
        f->layer = mt->frames[k].uv_layer;
        if (mt->frames[k].texture_index >= 0) {
            stex tmp;
            memset(&tmp, 0, sizeof tmp);
            texture_where(r, mt->frames[k].texture_index, path, &tmp);
            f->path = (char *)xcalloc(strlen(tmp.path) + 1, 1);
            strcpy(f->path, tmp.path);
            f->baked = tmp.baked;
            f->key = tmp.key;
        }
    }
    e->period = at;
}

/* The textures r's used materials show, added to s's: one entry per texture and alpha mode (a cutout
 * material reads the image's transparency, an opaque one ignores it), and one per animated material;
 * mtex[material] = entry or -1. */
static void snapshot_textures(snapshot *s, plob_result *r, const uint8_t *used, const char *path, int *mtex) {
    int *seen, ntex = plob_result_texture_count(r), nmat = plob_result_material_count(r), i;
    seen = (int *)xcalloc((size_t)ntex * 3 + 1, sizeof(int)); /* by texture and alpha mode */
    s->texs = (stex *)realloc(s->texs, sizeof(stex) * (size_t)(s->ntex + nmat + 1));
    if (!s->texs) abort();
    memset(s->texs + s->ntex, 0, sizeof(stex) * (size_t)(nmat + 1));
    for (i = 0; i < nmat; i++) {
        plob_material mt;
        int ti, am;
        mtex[i] = -1;
        if (!used[i]) continue;
        mt = plob_result_material(r, i);
        ti = mt.texture_index >= 0 || mt.animation != PLOB_ANIM_FRAMES ? mt.texture_index : mt.frames[0].texture_index;
        am = alpha_mode(&mt);
        if (mt.file) { /* a material file: its own slot, the file and the params the model set */
            const plob_mat *mf = plob_result_material_file(r, i);
            stex *e = &s->texs[s->ntex];
            char err[300];
            size_t len;
            int k, c;
            e->alpha = am;
            snprintf(e->name, sizeof e->name, "%s", mt.name);
            snprintf(e->file, sizeof e->file, "%s", mt.file);
            if (tools_resolve(mt.origin ? mt.origin : path ? path : "", mt.file, e->path, sizeof e->path, err, sizeof err) != 0)
                texture_file_path(mt.origin ? mt.origin : path ? path : "", mt.file, e->path, sizeof e->path);
            len = strlen(e->path);
            if (len + 1 < sizeof e->path) e->path[len++] = '\x1f', e->path[len] = 0;
            for (k = 0; mf && k < plob_mat_param_count(mf); k++) {
                plob_mat_param pp = plob_mat_param_get(mf, k);
                if (!pp.overridden) continue;
                len += (size_t)snprintf(e->path + len, len < sizeof e->path ? sizeof e->path - len : 0, "%s=", pp.name);
                for (c = 0; c < pp.ncomp && len < sizeof e->path; c++)
                    len += (size_t)snprintf(e->path + len, sizeof e->path - len, "%.17g%s", pp.value[c], c + 1 < pp.ncomp ? "," : ";");
            }
            e->key = -1;
            texture_anim(r, &mt, path, e);
            s->animated |= e->anim != PLOB_ANIM_NONE;
            mtex[i] = s->ntex++;
            continue;
        }
        if (ti < 0 || ti >= ntex) continue;
        if (mt.animation != PLOB_ANIM_NONE) { /* its own entry: the group gets the material's transform */
            stex *e = &s->texs[s->ntex];
            e->alpha = am;
            texture_where(r, ti, path, e);
            texture_anim(r, &mt, path, e);
            s->animated = 1;
            mtex[i] = s->ntex++;
            continue;
        }
        if (!seen[3 * ti + am]) {
            stex *e = &s->texs[s->ntex];
            e->alpha = am;
            texture_where(r, ti, path, e);
            seen[3 * ti + am] = ++s->ntex;
        }
        mtex[i] = seen[3 * ti + am] - 1;
    }
    free(seen);
}

static void mark_used(const plob_mesh *m, uint8_t *used) {
    int i;
    for (i = 0; i < m->nfaces; i++)
        if (m->face_material[i] >= 0 && m->face_material[i] < m->nmaterials) used[m->face_material[i]] = 1;
}

/* A mesh to draw beside the current object: where it is placed, and its result's materials. */
typedef struct other {
    plob_mesh m;
    plob_tris t;
    double M[12];    /* a placed model's transform (3x4); identity for the model's own objects */
    const int *mtex;
    const Color *mc;
} other;

typedef struct others {
    other *v;
    int n, cap;
    void **own;      /* the tables of the placed models */
    int nown;
} others;

static void placed(const double *A, const double *B, double *C) { /* C = A B, 3x4 */
    int a, b;
    for (a = 0; a < 3; a++) {
        for (b = 0; b < 4; b++) C[4 * a + b] = A[4 * a] * B[b] + A[4 * a + 1] * B[4 + b] + A[4 * a + 2] * B[8 + b];
        C[4 * a + 3] += A[4 * a + 3];
    }
}

/* The normals' matrix under M: the inverse transpose, by its cofactors (3x3). Returns M's determinant. */
static double normal_matrix(const double *M, double *IT) {
    double d = M[0] * (M[5] * M[10] - M[6] * M[9]) - M[1] * (M[4] * M[10] - M[6] * M[8]) + M[2] * (M[4] * M[9] - M[5] * M[8]);
    double sg = d < 0 ? -1 : 1;
    IT[0] = (M[5] * M[10] - M[6] * M[9]) * sg, IT[1] = (M[6] * M[8] - M[4] * M[10]) * sg, IT[2] = (M[4] * M[9] - M[5] * M[8]) * sg;
    IT[3] = (M[2] * M[9] - M[1] * M[10]) * sg, IT[4] = (M[0] * M[10] - M[2] * M[8]) * sg, IT[5] = (M[1] * M[8] - M[0] * M[9]) * sg;
    IT[6] = (M[1] * M[6] - M[2] * M[5]) * sg, IT[7] = (M[2] * M[4] - M[0] * M[6]) * sg, IT[8] = (M[0] * M[5] - M[1] * M[4]) * sg;
    return d;
}

/* r's exported meshes but skip, and those of the models it places, under M. mtex and mc are r's
 * tables, or NULL for a placed model: they are made here, its textures found from its own file. */
static void others_add(others *L, snapshot *s, plob_result *r, int skip, const double *M, const char *path, const int *mtex, const Color *mc) {
    int o, i, nobj = plob_result_object_count(r), nmat = plob_result_material_count(r);
    if (!mtex) {
        uint8_t *used = (uint8_t *)xcalloc((size_t)nmat + 1, 1);
        int *mt = (int *)xcalloc((size_t)nmat + 1, sizeof(int));
        Color *c = (Color *)xcalloc((size_t)nmat + 1, sizeof(Color));
        for (o = 0; o < nobj; o++) {
            plob_object ob = plob_result_object(r, o);
            plob_mesh m;
            if (!ob.exported || ob.kind == PLOB_OBJECT_INSTANCE) continue;
            plob_result_object_mesh(r, o, &m);
            mark_used(&m, used);
        }
        for (i = 0; i < nmat; i++) c[i] = material_color(r, i);
        snapshot_textures(s, r, used, path, mt);
        free(used);
        L->own = (void **)realloc(L->own, sizeof(void *) * (size_t)(L->nown + 2));
        if (!L->own) abort();
        L->own[L->nown++] = mt;
        L->own[L->nown++] = c;
        mtex = mt;
        mc = c;
    }
    for (o = 0; o < nobj; o++) {
        plob_object ob = plob_result_object(r, o);
        other *x;
        if (!ob.exported) continue;
        if (ob.kind == PLOB_OBJECT_INSTANCE) {
            double C[12];
            placed(M, ob.transform, C);
            others_add(L, s, plob_result_instance_result(r, o), -1, C, plob_result_instance(r, o).id, NULL, NULL);
            continue;
        }
        if (o == skip) continue;
        if (L->n == L->cap) {
            L->cap = L->cap ? 2 * L->cap : 16;
            L->v = (other *)realloc(L->v, sizeof(other) * (size_t)L->cap);
            if (!L->v) abort();
        }
        x = &L->v[L->n++];
        plob_result_object_mesh(r, o, &x->m);
        plob_result_object_tris(r, o, &x->t);
        memcpy(x->M, M, sizeof x->M);
        x->mtex = mtex;
        x->mc = mc;
    }
}

/* the texture entry a triangle's face shows, + 1; 0: untextured */
static int tri_entry(const plob_mesh *m, const plob_tris *t, const int *mtex, int i) {
    int f = t->tri_face[i], mat = f >= 0 && f < m->nfaces ? m->face_material[f] : -1;
    int e = mat >= 0 && mat < m->nmaterials ? mtex[mat] : -1;
    return e >= 0 && (m->face_flags[f] & PLOB_FACE_HAS_UV) ? e + 1 : 0;
}

/* how many of a mesh's faces show each texture, and how many can't: they have no UVs */
static void count_textured(snapshot *s, const plob_mesh *m, const int *mtex) {
    int i;
    for (i = 0; i < m->nfaces; i++) {
        int mat = m->face_material[i], e = mat >= 0 && mat < m->nmaterials ? mtex[mat] : -1;
        if (e < 0) continue;
        if (m->face_flags[i] & PLOB_FACE_HAS_UV) s->texs[e].nfaces++;
        else s->texs[e].nfaces_nouv++;
    }
}

/* Triangle i as the soup's o-th to (o + 2)-th vertex. d: the determinant of the transform M (NULL:
 * none), whose winding is reversed where it mirrors; IT: its normals' matrix. */
static void put_tri(snapshot *s, const plob_mesh *m, const plob_tris *t, const Color *mc, int i, int o, const double *M, const double *IT, double d) {
    int f = t->tri_face[i], mat = f >= 0 && f < m->nfaces ? m->face_material[f] : 0, k, a;
    Color c = mat >= 0 && mat < m->nmaterials ? mc[mat] : mc[0];
    for (k = 0; k < 3; k++, o++) {
        int v = t->indices[3 * i + (M && d < 0 && k ? 3 - k : k)];
        const double *p = t->positions + 3 * v, *n = t->normals + 3 * v;
        double nn[3] = {n[0], n[1], n[2]}, l = 1;
        if (M) {
            for (a = 0; a < 3; a++) nn[a] = IT[3 * a] * n[0] + IT[3 * a + 1] * n[1] + IT[3 * a + 2] * n[2];
            l = sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
        }
        for (a = 0; a < 3; a++) {
            s->tpos[3 * o + a] = (float)(M ? M[4 * a] * p[0] + M[4 * a + 1] * p[1] + M[4 * a + 2] * p[2] + M[4 * a + 3] : p[a]);
            s->tnrm[3 * o + a] = (float)(l > 0 ? nn[a] / l : 0);
        }
        if (t->uvs) {
            s->tuv[2 * o] = (float)t->uvs[2 * v];
            s->tuv[2 * o + 1] = (float)t->uvs[2 * v + 1];
        }
        for (a = 1; a < s->nuvl; a++) { /* other UV layers; the default UVs where a face has none */
            int has = a < t->nuv_layers && f >= 0 && f < m->nfaces && (m->face_uv_layers[f] >> a & 1);
            s->tuvl[a][2 * o] = has ? (float)t->layer_uvs[a][2 * v] : s->tuv[2 * o];
            s->tuvl[a][2 * o + 1] = has ? (float)t->layer_uvs[a][2 * v + 1] : s->tuv[2 * o + 1];
        }
        s->tcol[4 * o + 0] = c.r;
        s->tcol[4 * o + 1] = c.g;
        s->tcol[4 * o + 2] = c.b;
        if (f >= 0 && f < m->nfaces && (m->face_flags[f] & PLOB_FACE_HAS_COLOR)) /* corner colors multiply, as shown */
            for (a = 0; a < 3; a++) s->tcol[4 * o + a] = (unsigned char)(s->tcol[4 * o + a] * srgb_from_linear(t->colors[4 * v + a]) + 0.5f);
        s->tcol[4 * o + 3] = 255;
    }
}

/* The groups of a run of the soup from vertex `first` on, with gstart[e] triangles before entry e's
 * (e 0: untextured). Returns how many. */
static int add_groups(snapshot *s, sgroup *G, const int *gstart, int first) {
    int g, n = 0;
    for (g = 0; g <= s->ntex; g++)
        if (gstart[g + 1] > gstart[g]) {
            G[n].tex = g - 1;
            G[n].first = first + 3 * gstart[g];
            G[n++].count = 3 * (gstart[g + 1] - gstart[g]);
        }
    return n;
}

/* The other objects of the result, as one ghost: triangles and polygon edges, first those of the
 * objects that can be drawn as they are (none with solid 0). */
static void snapshot_ghosts(snapshot *s, plob_result *r, int cur, int solid) {
    fbuf pos = {0}, nrm = {0};
    int j, o, i, k;
    float *edges = NULL;
    int nedges = 0;
    for (j = 0; j < 2 * s->nobjects; j++) { /* twice over the objects: the solid ones, then the rest */
        plob_mesh m;
        plob_tris t;
        ekeys poly = {0};
        float *seg;
        int nseg, draws;
        plob_object ob;
        if (j == s->nobjects) s->nsolid_tv = pos.n / 3, s->nsolid_edge = nedges;
        o = j % s->nobjects;
        ob = plob_result_object(r, o);
        draws = solid && ob.exported;
        if (draws != (j < s->nobjects)) continue;
        if (ob.kind == PLOB_OBJECT_INSTANCE) { /* a placed model: its flattened triangles, transformed */
            plob_flat fl;
            const double *M = ob.transform;
            double IT[9], d = normal_matrix(M, IT);
            plob_result_flatten(plob_result_instance_result(r, o), &fl);
            for (i = 0; i < fl.tris.ntris; i++)
                for (k = 0; k < 3; k++) {
                    int v = fl.tris.indices[3 * i + (d < 0 && k ? 3 - k : k)], a;
                    const double *p = fl.tris.positions + 3 * v, *n = fl.tris.normals + 3 * v;
                    double q[3], nn[3], l;
                    for (a = 0; a < 3; a++) {
                        q[a] = M[4 * a] * p[0] + M[4 * a + 1] * p[1] + M[4 * a + 2] * p[2] + M[4 * a + 3];
                        nn[a] = IT[3 * a] * n[0] + IT[3 * a + 1] * n[1] + IT[3 * a + 2] * n[2];
                    }
                    l = sqrt(nn[0] * nn[0] + nn[1] * nn[1] + nn[2] * nn[2]);
                    for (a = 0; a < 3; a++) nn[a] = l > 0 ? nn[a] / l : 0;
                    fb_push(&pos, q);
                    fb_push(&nrm, nn);
                    bounds_add(s->gmin, s->gmax, &s->has_ghost_bounds, q);
                    if (draws) bounds_add(s->omin, s->omax, &s->has_solid_bounds, q);
                }
            continue;
        }
        if (o == cur) continue;
        plob_result_object_mesh(r, o, &m);
        plob_result_object_tris(r, o, &t);
        for (i = 0; i < t.ntris; i++)
            for (k = 0; k < 3; k++) {
                int v = t.indices[3 * i + k];
                fb_push(&pos, t.positions + 3 * v);
                fb_push(&nrm, t.normals + 3 * v);
            }
        for (i = 0; i < m.nverts; i++) {
            bounds_add(s->gmin, s->gmax, &s->has_ghost_bounds, m.positions + 3 * i);
            if (draws) bounds_add(s->omin, s->omax, &s->has_solid_bounds, m.positions + 3 * i);
        }
        for (i = 0; i < m.nfaces; i++)
            for (k = 0; k < m.face_size[i]; k++)
                ek_push(&poly, m.face_verts[m.face_start[i] + k], m.face_verts[m.face_start[i] + (k + 1) % m.face_size[i]]);
        ek_unique(&poly);
        seg = ek_segments(&poly, NULL, m.positions, m.nverts, &nseg);
        edges = (float *)realloc(edges, sizeof(float) * 6 * (size_t)(nedges + nseg) + 1);
        if (!edges) abort();
        memcpy(edges + 6 * nedges, seg, sizeof(float) * 6 * (size_t)nseg);
        nedges += nseg;
        free(seg);
        free(poly.k);
    }
    s->nghost_tv = pos.n / 3;
    s->ghost_tpos = pos.v;
    s->ghost_tnrm = nrm.v;
    s->nghost_edge = nedges;
    s->ghost_edge = edges;
}

/* Build the render-ready state from a result. 'final' adds the elements flagged by the final
 * checks (step 0) to this step's flagged elements. 'path' is the model's file (textures are found
 * relative to it, baked ones in out/bake/: tools/paths.c). */
static snapshot *snapshot_build(plob_result *r, const char *path, int gen, int step, int final) {
    snapshot *s = (snapshot *)xcalloc(1, sizeof *s);
    plob_mesh m;
    plob_tris t;
    Color *mc;
    const uint8_t *fsel;
    uint8_t *fdiag;
    ekeys poly = {0}, tri = {0}, selfe = {0}, diage = {0};
    fbuf selv = {0}, diagv = {0};
    others L = {0};
    int i, k, g, nsel_t = 0, ndiag_t = 0, nmat = plob_result_material_count(r), solid = 1, *mtex, *gstart, *slot;
    uint8_t *used;

    plob_result_mesh(r, &m);
    plob_result_tris(r, &t);
    s->gen = gen;
    s->step = step;
    s->nverts = m.nverts;
    s->nfaces = m.nfaces;
    s->ntris = t.ntris;
    s->sel_kind = m.selection_kind;
    s->nobjects = plob_result_object_count(r);
    {
        int ax;
        double at;
        s->sym_axis = plob_result_symmetry(r, &ax, &at) ? ax : -1;
        s->sym_at = (float)at;
    }
    s->cur_object = plob_result_current_object(r);
    if (s->cur_object >= 0) {
        plob_object ob = plob_result_object(r, s->cur_object);
        snprintf(s->object_name, sizeof s->object_name, "%s", ob.name ? ob.name : "");
        solid = ob.exported; /* a bake source lies on what it's baked to: that one a ghost */
    }

    mc = (Color *)xcalloc((size_t)nmat + 1, sizeof(Color));
    for (i = 0; i < nmat; i++) mc[i] = material_color(r, i);
    mtex = (int *)xcalloc((size_t)nmat + 1, sizeof(int));
    used = (uint8_t *)xcalloc((size_t)nmat + 1, 1);
    mark_used(&m, used);
    for (i = 0; solid && i < s->nobjects; i++) {
        plob_object ob = plob_result_object(r, i);
        plob_mesh om;
        if (i == s->cur_object || !ob.exported || ob.kind == PLOB_OBJECT_INSTANCE) continue;
        plob_result_object_mesh(r, i, &om);
        mark_used(&om, used);
    }
    snapshot_textures(s, r, used, path, mtex);
    free(used);
    if (solid) {
        static const double id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        others_add(&L, s, r, s->cur_object, id, path, mtex, mc);
    }
    fsel = m.selection_kind == PLOB_FACE ? m.face_selected : NULL;

    /* elements flagged by warnings and errors of this step */
    fdiag = (uint8_t *)xcalloc((size_t)m.nfaces + 1, 1);
    for (i = 0; i < plob_result_diag_count(r); i++) {
        const plob_diag *d = plob_result_diag(r, i);
        if (d->severity < PLOB_WARNING) continue;
        if (!(d->step == step && step > 0) && !(final && d->step == 0)) continue;
        for (k = 0; k < d->nelems && d->object == s->cur_object; k++) {
            if (d->kind == PLOB_FACE && d->elems[k] >= 0 && d->elems[k] < m.nfaces) fdiag[d->elems[k]] = 1;
            else if (d->kind == PLOB_EDGE) ek_push(&diage, d->elems[2 * k], d->elems[2 * k + 1]);
            else if (d->kind == PLOB_VERT && d->elems[k] >= 0 && d->elems[k] < m.nverts) fb_push(&diagv, m.positions + 3 * d->elems[k]);
        }
    }

    count_textured(s, &m, mtex);
    for (k = 0; k < L.n; k++) count_textured(s, &L.v[k].m, L.v[k].mtex);

    /* triangle soup, grouped: untextured first, then by texture; the other objects' after it, the same way */
    s->ntv = 3 * t.ntris;
    for (k = 0; k < L.n; k++) s->notv += 3 * L.v[k].t.ntris;
    s->nuvl = t.nuv_layers;
    for (k = 0; k < L.n; k++)
        if (L.v[k].t.nuv_layers > s->nuvl) s->nuvl = L.v[k].t.nuv_layers;
    {
        size_t n = (size_t)s->ntv + (size_t)s->notv;
        s->tpos = (float *)xcalloc(n * 3 + 1, sizeof(float));
        s->tnrm = (float *)xcalloc(n * 3 + 1, sizeof(float));
        s->tsel = (float *)xcalloc(n * 2 + 1, sizeof(float));
        s->tuv = (float *)xcalloc(n * 2 + 1, sizeof(float));
        if (s->nuvl > 1) {
            s->tuvl = (float **)xcalloc((size_t)s->nuvl, sizeof(float *));
            for (k = 1; k < s->nuvl; k++) s->tuvl[k] = (float *)xcalloc(n * 2 + 1, sizeof(float));
        }
        s->tcol = (unsigned char *)xcalloc(n * 4 + 1, 1);
    }
    s->groups = (sgroup *)xcalloc(2 * ((size_t)s->ntex + 1), sizeof(sgroup));
    gstart = (int *)xcalloc((size_t)s->ntex + 2, sizeof(int));
    slot = (int *)xcalloc((size_t)t.ntris + 1, sizeof(int));
    for (i = 0; i < t.ntris; i++) gstart[tri_entry(&m, &t, mtex, i) + 1]++;
    for (g = 0; g <= s->ntex; g++) gstart[g + 1] += gstart[g];
    s->ngroups = add_groups(s, s->groups, gstart, 0);
    for (i = 0; i < t.ntris; i++) {
        int f = t.tri_face[i], sel = fsel && f >= 0 && f < m.nfaces && fsel[f];
        slot[i] = gstart[tri_entry(&m, &t, mtex, i)]++;
        if (sel) nsel_t++;
        if (f >= 0 && f < m.nfaces && fdiag[f]) ndiag_t++;
        put_tri(s, &m, &t, mc, i, 3 * slot[i], NULL, NULL, 1);
        for (k = 0; k < 3; k++) s->tsel[2 * (3 * slot[i] + k)] = sel ? 1.0f : 0.0f;
    }
    memset(gstart, 0, sizeof(int) * (size_t)(s->ntex + 2));
    for (k = 0; k < L.n; k++)
        for (i = 0; i < L.v[k].t.ntris; i++) gstart[tri_entry(&L.v[k].m, &L.v[k].t, L.v[k].mtex, i) + 1]++;
    for (g = 0; g <= s->ntex; g++) gstart[g + 1] += gstart[g];
    s->nogroups = add_groups(s, s->groups + s->ngroups, gstart, s->ntv);
    for (k = 0; k < L.n; k++) {
        const other *x = &L.v[k];
        double IT[9], d = normal_matrix(x->M, IT);
        for (i = 0; i < x->t.ntris; i++)
            put_tri(s, &x->m, &x->t, x->mc, i, s->ntv + 3 * gstart[tri_entry(&x->m, &x->t, x->mtex, i)]++, x->M, IT, d);
    }
    s->nsel_tv = 3 * nsel_t;
    s->sel_tpos = (float *)xcalloc((size_t)s->nsel_tv * 3 + 1, sizeof(float));
    s->sel_tnrm = (float *)xcalloc((size_t)s->nsel_tv * 3 + 1, sizeof(float));
    s->ndiag_face_tv = 3 * ndiag_t;
    s->diag_tpos = (float *)xcalloc((size_t)s->ndiag_face_tv * 3 + 1, sizeof(float));
    for (i = 0, nsel_t = 0, ndiag_t = 0; i < t.ntris; i++) {
        int f = t.tri_face[i];
        if (f < 0 || f >= m.nfaces) continue;
        if (fsel && fsel[f]) {
            memcpy(s->sel_tpos + 9 * nsel_t, s->tpos + 9 * slot[i], sizeof(float) * 9);
            memcpy(s->sel_tnrm + 9 * nsel_t, s->tnrm + 9 * slot[i], sizeof(float) * 9);
            nsel_t++;
        }
        if (fdiag[f]) memcpy(s->diag_tpos + 9 * ndiag_t++, s->tpos + 9 * slot[i], sizeof(float) * 9);
    }

    /* polygon edges, triangle diagonals, edges of selected faces */
    for (i = 0; i < m.nfaces; i++) {
        int n = m.face_size[i], st = m.face_start[i];
        for (k = 0; k < n; k++) {
            int a = m.face_verts[st + k], b = m.face_verts[st + (k + 1) % n];
            ek_push(&poly, a, b);
            if (fsel && fsel[i]) ek_push(&selfe, a, b);
        }
    }
    for (i = 0; i < t.ntris; i++)
        for (k = 0; k < 3; k++)
            ek_push(&tri, t.source_vert[t.indices[3 * i + k]], t.source_vert[t.indices[3 * i + (k + 1) % 3]]);
    ek_unique(&poly);
    ek_unique(&tri);
    ek_unique(&selfe);
    ek_unique(&diage);
    s->edge = ek_segments(&poly, NULL, m.positions, m.nverts, &s->nedge);
    s->wire = ek_segments(&tri, &poly, m.positions, m.nverts, &s->nwire);
    s->sel_fedge = ek_segments(&selfe, NULL, m.positions, m.nverts, &s->nsel_fedge);
    s->diag_edge = ek_segments(&diage, NULL, m.positions, m.nverts, &s->ndiag_edge);
    s->ndiag_vert = diagv.n / 3;
    s->diag_vert = diagv.v;

    /* loose edges */
    s->nloose = m.nloose;
    s->loose = (float *)xcalloc((size_t)m.nloose * 6 + 1, sizeof(float));
    for (i = 0; i < m.nloose; i++)
        for (k = 0; k < 3; k++) {
            s->loose[6 * i + k] = (float)m.positions[3 * m.loose_edges[2 * i] + k];
            s->loose[6 * i + 3 + k] = (float)m.positions[3 * m.loose_edges[2 * i + 1] + k];
        }

    /* selection: count, bounds, edges and vertices */
    if (m.selection_kind == PLOB_FACE) {
        for (i = 0; i < m.nfaces; i++) {
            if (!m.face_selected[i]) continue;
            s->sel_count++;
            for (k = 0; k < m.face_size[i]; k++)
                bounds_add(s->smin, s->smax, &s->has_sel_bounds, m.positions + 3 * m.face_verts[m.face_start[i] + k]);
        }
    } else if (m.selection_kind == PLOB_EDGE) {
        s->sel_count = m.nselected_edges;
        s->nsel_edge = m.nselected_edges;
        s->sel_edge = (float *)xcalloc((size_t)m.nselected_edges * 6 + 1, sizeof(float));
        for (i = 0; i < m.nselected_edges; i++) {
            const double *a = m.positions + 3 * m.selected_edges[2 * i], *b = m.positions + 3 * m.selected_edges[2 * i + 1];
            for (k = 0; k < 3; k++) {
                s->sel_edge[6 * i + k] = (float)a[k];
                s->sel_edge[6 * i + 3 + k] = (float)b[k];
            }
            bounds_add(s->smin, s->smax, &s->has_sel_bounds, a);
            bounds_add(s->smin, s->smax, &s->has_sel_bounds, b);
        }
    } else if (m.selection_kind == PLOB_VERT) {
        for (i = 0; i < m.nverts; i++) {
            if (!m.vert_selected[i]) continue;
            s->sel_count++;
            fb_push(&selv, m.positions + 3 * i);
            bounds_add(s->smin, s->smax, &s->has_sel_bounds, m.positions + 3 * i);
        }
    }
    s->nsel_vert = selv.n / 3;
    s->sel_vert = selv.v;
    for (i = 0; i < m.nverts; i++) bounds_add(s->bmin, s->bmax, &s->has_bounds, m.positions + 3 * i);

    /* markers */
    s->nmarkers = plob_result_marker_count(r);
    s->markers = (smarker *)xcalloc((size_t)s->nmarkers + 1, sizeof(smarker));
    for (i = 0; i < s->nmarkers; i++) {
        plob_marker mk = plob_result_marker(r, i);
        snprintf(s->markers[i].name, sizeof s->markers[i].name, "%s", mk.name ? mk.name : "");
        for (k = 0; k < 3; k++) {
            s->markers[i].at[k] = (float)mk.at[k];
            s->markers[i].dir[k] = (float)mk.dir[k];
        }
        if (!s->has_bounds) bounds_add(s->bmin, s->bmax, &s->has_bounds, mk.at);
    }

    snapshot_ghosts(s, r, s->cur_object, solid);

    s->bytes = sizeof *s + ((size_t)s->ntv + (size_t)s->notv) * (44 + 8 * (size_t)(s->nuvl > 1 ? s->nuvl - 1 : 0)) + (size_t)s->nsel_tv * 24 + (size_t)s->ndiag_face_tv * 12 +
               (size_t)s->nghost_tv * 24 + (size_t)s->nghost_edge * 24 + (size_t)s->ntex * sizeof(stex) +
               ((size_t)s->nedge + s->nwire + s->nloose + s->nsel_edge + s->nsel_fedge + s->ndiag_edge) * 24 +
               ((size_t)s->nsel_vert + s->ndiag_vert) * 12 + (size_t)s->nmarkers * sizeof(smarker);
    free(mc);
    free(mtex);
    for (i = 0; i < L.nown; i++) free(L.own[i]);
    free(L.own);
    free(L.v);
    free(gstart);
    free(slot);
    free(fdiag);
    free(poly.k);
    free(tri.k);
    free(selfe.k);
    free(diage.k);
    return s;
}

/* ------------------------------------------------------------------ the model and its workers */

/* Three workers share one list of wanted steps. One of them is always kept free for the step on
 * screen ('want'); the others prefetch its neighbours. A run can't be interrupted, so without the
 * reserved worker a jump could wait behind a prefetch. */
#define NWORKERS 3

typedef struct worker {
    struct model *m;
    int index;
    pthread_t thread;
    int started;
    int step;     /* being computed, -1 idle */
    int prefetch; /* ... as a prefetch */
} worker;

struct model {
    char *path;
    const char *name;
    /* main thread */
    double next_check;
    file_stamp stamp;
    int have_stamp;
    sdoc *doc, *prev_doc;
    int ever_loaded, load_failed, nload_errors;
    sdiag *load_errors;
    snapshot **slot; /* cache, by step: doc->nsteps + 1 */
    int nslots;
    size_t cache_bytes;
    unsigned long long tick;
    /* shared with the workers, under mu */
    pthread_mutex_t mu;
    pthread_cond_t cv;
    worker w[NWORKERS];
    int quit, reload, loading, next_gen;
    int jobs_gen;  /* the document generation 'want' and 'jobs' are for */
    int want;      /* the step on screen, when it still has to be computed; -1 otherwise */
    int want_settled; /* 'want' hasn't changed for a moment (not scrubbing) */
    double want_since;
    int njobs, jobs[MAX_JOBS]; /* prefetches, nearest first */
    sdoc *wdoc;    /* newest good document: the one new jobs run on */
    sdoc *out_doc; /* results waiting for the main thread */
    snapshot *out_doc_snap;
    int out_failed, out_nerrors, out_unchanged;
    sdiag *out_errors;
    int nout;
    snapshot *out[MAX_DONE];
};

/* Free a document once no worker runs it (under mu). */
static void doc_release(sdoc *d) {
    if (!d) return;
    if (d->users > 0) d->doomed = 1;
    else doc_free(d);
}

typedef struct load_out {
    sdoc *doc;
    snapshot *snap;
    sdiag *errors;
    int nerrors;
    int unchanged;
} load_out;

static void load_error(load_out *o, const char *fmt, const char *a, const char *b) {
    char msg[1024];
    snprintf(msg, sizeof msg, fmt, a, b);
    o->nerrors = 1;
    o->errors = (sdiag *)xcalloc(1, sizeof(sdiag));
    o->errors[0].severity = PLOB_ERROR;
    o->errors[0].code = sdup("file");
    o->errors[0].message = sdup(msg);
}

/* Read, load and run the file (worker thread). 'cur' is the current good document. */
static void worker_load(const char *path, const sdoc *cur, int gen, load_out *o) {
    size_t len = 0;
    int err = 0, i, n;
    char *text = read_file(path, &len, &err);
    plob_program *p;
    plob_result *r;
    double t0;
    memset(o, 0, sizeof *o);
    if (!text) {
        load_error(o, "cannot read %s: %s", path, strerror(err));
        return;
    }
    if (cur && cur->len == len && !memcmp(cur->text, text, len)) {
        free(text);
        o->unchanged = 1;
        return;
    }
    p = plob_load(text, len, path);
    if (!p) {
        free(text);
        load_error(o, "%s: out of memory%s", path, "");
        return;
    }
    if (!plob_program_ok(p)) {
        n = plob_program_diag_count(p);
        o->errors = (sdiag *)xcalloc((size_t)n + 1, sizeof(sdiag));
        for (i = 0; i < n; i++) /* errors first, then the rest */
            if (plob_program_diag(p, i)->severity == PLOB_ERROR) diag_copy(&o->errors[o->nerrors++], plob_program_diag(p, i));
        for (i = 0; i < n; i++)
            if (plob_program_diag(p, i)->severity != PLOB_ERROR) diag_copy(&o->errors[o->nerrors++], plob_program_diag(p, i));
        if (!o->nerrors) {
            free(o->errors);
            load_error(o, "%s: the file failed to load%s", path, "");
        }
        plob_program_free(p);
        free(text);
        return;
    }
    t0 = now_seconds();
    r = tools_run(p, PLOB_ALL_STEPS);
    if (!r) abort();
    o->doc = doc_build(path, text, len, p, r, now_seconds() - t0, gen);
    if (!o->doc->fail_step) {
        o->snap = snapshot_build(r, path, gen, o->doc->nsteps, 1);
        plob_result_free(r);
    } else {
        plob_result_free(r);
        r = tools_run(p, o->doc->last_ok);
        o->snap = snapshot_build(r, path, gen, o->doc->last_ok, 0);
        plob_result_free(r);
    }
}

static int in_progress(const model *m, int step) {
    int k;
    for (k = 0; k < NWORKERS; k++)
        if (m->w[k].step == step) return 1;
    return 0;
}

static void *worker_main(void *arg) {
    worker *self = (worker *)arg;
    model *m = self->m;
    pthread_mutex_lock(&m->mu);
    while (!m->quit) {
        if (m->reload && !m->loading) {
            load_out o;
            const sdoc *cur = m->wdoc;
            int gen = ++m->next_gen;
            m->reload = 0;
            m->loading = 1;
            pthread_mutex_unlock(&m->mu);
            worker_load(m->path, cur, gen, &o);
            pthread_mutex_lock(&m->mu);
            m->loading = 0;
            if (o.doc) {
                if (m->out_doc) { /* the main thread never saw the previous one */
                    doc_release(m->out_doc);
                    snapshot_free(m->out_doc_snap);
                }
                m->out_doc = o.doc;
                m->out_doc_snap = o.snap;
                m->wdoc = o.doc;
                m->want = -1;
                m->njobs = 0;
                m->out_failed = 0;
                m->out_unchanged = 0;
                diags_free(m->out_errors, m->out_nerrors);
                m->out_errors = NULL;
                m->out_nerrors = 0;
            } else if (o.unchanged) {
                m->out_unchanged = 1;
                m->out_failed = 0;
                diags_free(m->out_errors, m->out_nerrors);
                m->out_errors = NULL;
                m->out_nerrors = 0;
            } else {
                diags_free(m->out_errors, m->out_nerrors);
                m->out_errors = o.errors;
                m->out_nerrors = o.nerrors;
                m->out_failed = 1;
                m->out_unchanged = 0;
            }
            pthread_cond_broadcast(&m->cv);
            continue;
        }
        if (m->wdoc && m->jobs_gen == m->wdoc->gen) {
            int step = -1, prefetch = 0, k, busy_pf = 0, busy_want = 0;
            for (k = 0; k < NWORKERS; k++) {
                busy_pf += m->w[k].step >= 0 && m->w[k].prefetch;
                busy_want += m->w[k].step >= 0 && !m->w[k].prefetch;
            }
            /* while scrubbing, one step on screen at a time; once it settles, start it right away */
            if (m->want >= 0 && !in_progress(m, m->want) && (!busy_want || m->want_settled)) {
                step = m->want;
                m->want = -1;
            } else if (busy_pf < NWORKERS - 1) {
                while (m->njobs > 0 && step < 0) {
                    int j = m->jobs[0];
                    memmove(m->jobs, m->jobs + 1, sizeof(int) * (size_t)(m->njobs - 1));
                    m->njobs--;
                    if (!in_progress(m, j)) step = j;
                }
                prefetch = 1;
            }
            if (step >= 0) {
                sdoc *d = m->wdoc;
                plob_result *r;
                snapshot *s;
                d->users++;
                self->step = step;
                self->prefetch = prefetch;
                pthread_mutex_unlock(&m->mu);
                r = tools_run(d->prog, step);
                if (!r) abort();
                s = snapshot_build(r, d->path, d->gen, step, step == d->nsteps && plob_result_steps_run(r) == d->nsteps);
                plob_result_free(r);
                pthread_mutex_lock(&m->mu);
                self->step = -1;
                if (--d->users == 0 && d->doomed) doc_free(d);
                if (m->nout < MAX_DONE) m->out[m->nout++] = s;
                else snapshot_free(s);
                pthread_cond_broadcast(&m->cv);
                continue;
            }
        }
        pthread_cond_wait(&m->cv, &m->mu);
    }
    pthread_mutex_unlock(&m->mu);
    return NULL;
}

model *model_open(const char *path) {
    model *m = (model *)xcalloc(1, sizeof *m);
    const char *slash;
    int k;
    m->path = sdup(path);
    slash = strrchr(m->path, '/');
    m->name = slash ? slash + 1 : m->path;
    m->want = -1;
    m->have_stamp = stamp_file(path, &m->stamp);
    m->reload = 1;
    pthread_mutex_init(&m->mu, NULL);
    pthread_cond_init(&m->cv, NULL);
    for (k = 0; k < NWORKERS; k++) {
        m->w[k].m = m;
        m->w[k].index = k;
        m->w[k].step = -1;
        m->w[k].started = pthread_create(&m->w[k].thread, NULL, worker_main, &m->w[k]) == 0;
        if (!m->w[0].started) {
            fprintf(stderr, "plob-studio: cannot start a worker thread\n");
            abort();
        }
    }
    return m;
}

static void cache_clear(model *m) {
    int i;
    for (i = 0; i < m->nslots; i++) snapshot_release(m->slot[i]);
    free(m->slot);
    m->slot = NULL;
    m->nslots = 0;
    m->cache_bytes = 0;
}

static void cache_put(model *m, snapshot *s) {
    if (!m->doc || s->gen != m->doc->gen || s->step < 0 || s->step >= m->nslots) {
        snapshot_free(s);
        return;
    }
    if (m->slot[s->step]) { /* computed twice */
        snapshot_free(s);
        return;
    }
    s->refs = 1;
    s->used = ++m->tick;
    m->slot[s->step] = s;
    m->cache_bytes += s->bytes;
    while (m->cache_bytes > CACHE_BUDGET) { /* evict the least recently used, never the newest */
        int i, victim = -1;
        for (i = 0; i < m->nslots; i++)
            if (m->slot[i] && m->slot[i] != s && (victim < 0 || m->slot[i]->used < m->slot[victim]->used)) victim = i;
        if (victim < 0) break;
        m->cache_bytes -= m->slot[victim]->bytes;
        snapshot_release(m->slot[victim]);
        m->slot[victim] = NULL;
    }
}

void model_close(model *m) {
    int i;
    if (!m) return;
    pthread_mutex_lock(&m->mu);
    m->quit = 1;
    pthread_cond_broadcast(&m->cv);
    pthread_mutex_unlock(&m->mu);
    for (i = 0; i < NWORKERS; i++)
        if (m->w[i].started) pthread_join(m->w[i].thread, NULL);
    cache_clear(m);
    for (i = 0; i < m->nout; i++) snapshot_free(m->out[i]);
    if (m->out_doc) {
        doc_free(m->out_doc);
        snapshot_free(m->out_doc_snap);
    }
    diags_free(m->out_errors, m->out_nerrors);
    diags_free(m->load_errors, m->nload_errors);
    doc_free(m->doc);
    doc_free(m->prev_doc);
    pthread_mutex_destroy(&m->mu);
    pthread_cond_destroy(&m->cv);
    free(m->path);
    free(m);
}

int model_poll(model *m, double now) {
    int ev = 0, i;
    sdoc *new_doc = NULL;
    snapshot *new_snap = NULL;
    snapshot *got[MAX_DONE];
    int ngot = 0;

    if (now >= m->next_check) {
        file_stamp st;
        m->next_check = now + POLL_INTERVAL;
        if (stamp_file(m->path, &st)) {
            if (!m->have_stamp || st.sec != m->stamp.sec || st.nsec != m->stamp.nsec || st.size != m->stamp.size) {
                m->stamp = st;
                m->have_stamp = 1;
                pthread_mutex_lock(&m->mu);
                m->reload = 1;
                pthread_cond_broadcast(&m->cv);
                pthread_mutex_unlock(&m->mu);
            }
        }
    }

    pthread_mutex_lock(&m->mu);
    if (m->out_doc) {
        new_doc = m->out_doc;
        new_snap = m->out_doc_snap;
        m->out_doc = NULL;
        m->out_doc_snap = NULL;
    }
    if (m->out_failed) {
        diags_free(m->load_errors, m->nload_errors);
        m->load_errors = m->out_errors;
        m->nload_errors = m->out_nerrors;
        m->out_errors = NULL;
        m->out_nerrors = 0;
        m->out_failed = 0;
        ev |= MODEL_EV_LOAD_FAILED;
    }
    if (m->out_unchanged) {
        m->out_unchanged = 0;
        if (m->load_failed) {
            m->load_failed = 0;
            diags_free(m->load_errors, m->nload_errors);
            m->load_errors = NULL;
            m->nload_errors = 0;
        }
    }
    for (i = 0; i < m->nout; i++) got[ngot++] = m->out[i];
    m->nout = 0;
    pthread_mutex_unlock(&m->mu);

    if (new_doc) {
        cache_clear(m);
        pthread_mutex_lock(&m->mu); /* a worker may still be running the old one */
        doc_release(m->prev_doc);
        pthread_mutex_unlock(&m->mu);
        m->prev_doc = m->doc;
        m->doc = new_doc;
        m->ever_loaded = 1;
        m->nslots = new_doc->nsteps + 1;
        m->slot = (snapshot **)xcalloc((size_t)m->nslots, sizeof(snapshot *));
        cache_put(m, new_snap);
        if (!(ev & MODEL_EV_LOAD_FAILED)) {
            m->load_failed = 0;
            diags_free(m->load_errors, m->nload_errors);
            m->load_errors = NULL;
            m->nload_errors = 0;
        }
        ev |= MODEL_EV_LOADED;
    }
    if (ev & MODEL_EV_LOAD_FAILED) m->load_failed = 1;
    for (i = 0; i < ngot; i++) cache_put(m, got[i]);
    if (ngot) ev |= MODEL_EV_SNAPSHOT;
    return ev;
}

const sdoc *model_doc(const model *m) { return m->doc; }
const sdoc *model_prev_doc(const model *m) { return m->prev_doc; }
int model_load_failed(const model *m) { return m->load_failed; }
int model_load_error_count(const model *m) { return m->load_failed ? m->nload_errors : 0; }
const sdiag *model_load_error(const model *m, int i) { return &m->load_errors[i]; }
int model_ever_loaded(const model *m) { return m->ever_loaded; }
const char *model_path(const model *m) { return m->path; }
const char *model_name(const model *m) { return m->name; }

snapshot *model_get(model *m, int step) {
    int e;
    if (!m->doc) return NULL;
    e = doc_effective_step(m->doc, step);
    if (e < 0 || e >= m->nslots || !m->slot[e]) return NULL;
    m->slot[e]->used = ++m->tick;
    return m->slot[e];
}

/* Ask for a step, then for its neighbours: ahead (when playing) or on both sides. How far to
 * prefetch depends on how long a full run takes: everything for small files, a step or two either
 * way for big ones. */
void model_want(model *m, int step, int ahead) {
    const sdoc *d = m->doc;
    int list[MAX_JOBS], n = 0, i, radius, want, same;
    double per;
    if (!d) return;
    per = d->run_seconds > 0.001 ? d->run_seconds : 0.001;
    radius = (int)(1.2 / per);
    if (radius < 2) radius = 2;
    if (radius > d->nsteps) radius = d->nsteps;
    pthread_mutex_lock(&m->mu);
    want = doc_effective_step(d, step);
    if (m->slot[want] || in_progress(m, want)) want = -1;
#define WANT(s)                                                                                      \
    do {                                                                                             \
        int e_ = doc_effective_step(d, (s)), j_, dup_ = e_ == want;                                  \
        if ((s) < (d->nsteps ? 1 : 0) || (s) > d->nsteps || n >= MAX_JOBS) break;                   \
        if (m->slot[e_] || in_progress(m, e_)) break;                                                \
        for (j_ = 0; j_ < n; j_++) dup_ |= list[j_] == e_;                                           \
        if (!dup_) list[n++] = e_;                                                                   \
    } while (0)
    if (ahead) {
        for (i = 1; i <= radius + 4 && i <= 16; i++) WANT(step + i);
    } else {
        for (i = 1; i <= radius; i++) {
            WANT(step + i);
            WANT(step - i);
        }
    }
#undef WANT
    same = m->jobs_gen == d->gen && m->want == want && m->njobs == n && !memcmp(m->jobs, list, sizeof(int) * (size_t)n);
    if (m->want != want || m->jobs_gen != d->gen) {
        m->want_since = now_seconds();
        m->want_settled = 0;
    } else if (!m->want_settled && now_seconds() - m->want_since >= 0.06) {
        m->want_settled = 1;
        same = 0; /* wake a worker for it */
    }
    if (!same) {
        memcpy(m->jobs, list, sizeof(int) * (size_t)n);
        m->njobs = n;
        m->want = want;
        m->jobs_gen = d->gen;
        pthread_cond_broadcast(&m->cv);
    }
    pthread_mutex_unlock(&m->mu);
}
