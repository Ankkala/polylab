/* The texture images a model refers to. The library never opens files: a model names an image
 * (relative to itself) or a bake target, whose image `plob bake` writes to out/bake/. Here
 * each distinct path (and use: opaque or cutout, transparent palette index) gets a cache slot. A
 * loader thread decodes the files (PNG with the library's decoder through tools/png_read.c;
 * anything else with raylib's LoadImage); the main thread uploads them, and polls the files so a
 * re-saved or re-baked image shows within half a second. Until an image can be shown, its slot
 * gives a checker: neutral gray for a bake target that hasn't been baked, magenta for a missing or
 * unreadable file.
 *
 * A material file (`material.define ..., from:`) is a slot too: its path is the file's, then
 * MATSEP and the params the model sets ("age=0.6;tint=1,0.5,0.2"). The loader evaluates it to a
 * preview (tools/matpreview.c), and a change to the file evaluates it again. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "studio.h"

#include "render.h"
#include "rlgl.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define MAX_TEX 256
#define POLL_INTERVAL 0.5
#define RECENT 5.0       /* seconds: slots drawn this recently are watched */
#define EVICT 90.0       /* seconds: GPU textures of slots not drawn this long are unloaded */
#define RETRIES 4        /* a failed decode is retried (the file may have been mid-write) */
#define MATSEP '\x1f'    /* separates a material file's path from its params */
#define MAT_PREVIEW 512

int mat_preview(const plob_mat *m, int cap, rn_rgba *out, char *err, size_t errlen); /* matpreview.c */

typedef struct stamp {
    long long sec, nsec, size;
} stamp;

typedef struct tentry {
    char *path;
    int baked;
    int cutout;          /* decoded for a cutout/blend material */
    int key;             /* transparent palette index, or -1 */
    char err[200];       /* why the last load failed */
    int state;           /* TEX_* */
    Texture2D tex;       /* id 0: none uploaded */
    int has_stamp;       /* stamp of the file tex came from */
    stamp st;
    int pending;         /* a load is queued or running */
    int retries;
    double used;         /* last time it was drawn or acquired */
} tentry;

typedef struct tjob {
    int slot;
    char *path;
    int cutout, key;
    Image img;
    int ok;
    stamp st;
    char err[200];
} tjob;

static struct {
    int ready;
    tentry e[MAX_TEX];
    int n;
    Texture2D checker_missing, checker_unbaked;
    double next_poll, now;
    pthread_t thread;
    int started;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int quit;
    tjob req[MAX_TEX], done[MAX_TEX];
    int nreq, ndone;
} T;

static int stat_file(const char *path, stamp *st) {
    struct stat sb;
    char file[1024];
    const char *sep = strchr(path, MATSEP);
    if (sep) { /* a material file: its own stamp */
        snprintf(file, sizeof file, "%.*s", (int)(sep - path), path);
        path = file;
    }
    if (stat(path, &sb) != 0 || !S_ISREG(sb.st_mode)) return 0;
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

static int same_stamp(const stamp *a, const stamp *b) { return a->sec == b->sec && a->nsec == b->nsec && a->size == b->size; }

/* ------------------------------------------------------------------ decoding */

/* Give transparent texels (alpha 0) the average colour of their nearer opaque neighbours, growing
 * outward a ring per pass, so filtering and mipmaps blend an edge with its own colour instead of
 * the colour key's. Texels out of reach get the average opaque colour. Wraps like the texture. */
static void dilate(uint8_t *p, int w, int h) {
    size_t n = (size_t)w * (size_t)h, i;
    uint8_t *known = (uint8_t *)malloc(n), *next = (uint8_t *)malloc(n);
    unsigned long long sum[3] = {0, 0, 0}, cnt = 0;
    int pass, x, y, any = 1;
    if (!known || !next) {
        free(known);
        free(next);
        return;
    }
    for (i = 0; i < n; i++) {
        known[i] = p[4 * i + 3] > 0;
        if (known[i]) {
            sum[0] += p[4 * i];
            sum[1] += p[4 * i + 1];
            sum[2] += p[4 * i + 2];
            cnt++;
        }
    }
    if (cnt == n || cnt == 0) {
        free(known);
        free(next);
        return;
    }
    for (pass = 0; pass < 16 && any; pass++) {
        any = 0;
        memcpy(next, known, n);
        for (y = 0; y < h; y++)
            for (x = 0; x < w; x++) {
                size_t o = (size_t)y * (size_t)w + (size_t)x;
                int dx, dy, c = 0, r = 0, g = 0, b = 0;
                if (known[o]) continue;
                for (dy = -1; dy <= 1; dy++)
                    for (dx = -1; dx <= 1; dx++) {
                        size_t q = (size_t)((y + dy + h) % h) * (size_t)w + (size_t)((x + dx + w) % w);
                        if (!known[q]) continue;
                        r += p[4 * q];
                        g += p[4 * q + 1];
                        b += p[4 * q + 2];
                        c++;
                    }
                if (!c) continue;
                p[4 * o] = (uint8_t)(r / c);
                p[4 * o + 1] = (uint8_t)(g / c);
                p[4 * o + 2] = (uint8_t)(b / c);
                next[o] = 1;
                any = 1;
            }
        memcpy(known, next, n);
    }
    for (i = 0; i < n; i++)
        if (!known[i]) {
            p[4 * i] = (uint8_t)(sum[0] / cnt);
            p[4 * i + 1] = (uint8_t)(sum[1] / cnt);
            p[4 * i + 2] = (uint8_t)(sum[2] / cnt);
        }
    free(known);
    free(next);
}

/* Decode a file to RGBA8 (loader thread). */
/* A material file slot: load the file, set its params, evaluate the preview. */
static int decode_material(const char *spec, rn_rgba *im, char *err, size_t errlen) {
    const char *sep = strchr(spec, MATSEP), *p;
    char file[1024];
    FILE *f;
    char *src;
    long n;
    plob_mat *m;
    int rc;
    snprintf(file, sizeof file, "%.*s", (int)(sep - spec), spec);
    f = fopen(file, "rb");
    if (!f) {
        snprintf(err, errlen, "can't read %s", file);
        return 1;
    }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    src = (char *)malloc((size_t)(n > 0 ? n : 0) + 1);
    if (!src || (n > 0 && fread(src, 1, (size_t)n, f) != (size_t)n)) {
        fclose(f);
        free(src);
        snprintf(err, errlen, "can't read %s", file);
        return 1;
    }
    fclose(f);
    m = plob_mat_load(src, (size_t)n, file);
    free(src);
    for (p = sep + 1; *p;) { /* name=v[,v,v]; ... */
        char name[128];
        double v[3];
        int nv = 0;
        const char *eq = strchr(p, '=');
        if (!eq) break;
        snprintf(name, sizeof name, "%.*s", (int)(eq - p), p);
        p = eq + 1;
        while (nv < 3) {
            char *end;
            v[nv++] = strtod(p, &end);
            p = end;
            if (*p != ',') break;
            p++;
        }
        if (*p == ';') p++;
        plob_mat_set_param(m, name, v, nv, err, errlen);
    }
    if (!plob_mat_ok(m)) {
        const plob_diag *d = plob_mat_diag_count(m) ? plob_mat_diag(m, 0) : NULL;
        snprintf(err, errlen, "%s: %s", file, d ? d->message : "errors");
        plob_mat_free(m);
        return 1;
    }
    rc = mat_preview(m, MAT_PREVIEW, im, err, errlen);
    plob_mat_free(m);
    return rc;
}

static int decode(tjob *j) {
    rn_rgba im;
    int is_mat = strchr(j->path, MATSEP) != NULL;
    memset(&j->img, 0, sizeof j->img);
    j->err[0] = 0;
    if ((is_mat ? decode_material(j->path, &im, j->err, sizeof j->err) : rn_png_load_ex(j->path, j->key, &im, j->err, sizeof j->err)) == 0) {
        size_t bytes = (size_t)im.w * (size_t)im.h * 4;
        j->img.data = MemAlloc((unsigned int)bytes);
        if (!j->img.data) {
            rn_rgba_free(&im);
            return 0;
        }
        memcpy(j->img.data, im.rgba, bytes);
        j->img.width = im.w;
        j->img.height = im.h;
        j->img.mipmaps = 1;
        j->img.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8A8;
        rn_rgba_free(&im);
    } else if (is_mat) {
        return 0;
    } else { /* not a PNG the decoder takes (another format, interlaced): raylib's loader */
        j->img = LoadImage(j->path);
        if (!j->img.data || j->img.width <= 0 || j->img.height <= 0) return 0;
        ImageFormat(&j->img, PIXELFORMAT_UNCOMPRESSED_R8G8B8A8);
        if (!j->img.data) return 0;
    }
    if (j->cutout) dilate((uint8_t *)j->img.data, j->img.width, j->img.height);
    return 1;
}

/* ------------------------------------------------------------------ the loader thread */

static void *loader_main(void *arg) {
    (void)arg;
    pthread_mutex_lock(&T.mu);
    while (!T.quit) {
        tjob j;
        if (!T.nreq) {
            pthread_cond_wait(&T.cv, &T.mu);
            continue;
        }
        j = T.req[0];
        memmove(T.req, T.req + 1, sizeof(tjob) * (size_t)(T.nreq - 1));
        T.nreq--;
        pthread_mutex_unlock(&T.mu);
        j.ok = 0;
        memset(&j.img, 0, sizeof j.img);
        if (stat_file(j.path, &j.st)) j.ok = decode(&j);
        pthread_mutex_lock(&T.mu);
        if (T.ndone < MAX_TEX) T.done[T.ndone++] = j;
        else {
            UnloadImage(j.img);
            free(j.path);
        }
    }
    pthread_mutex_unlock(&T.mu);
    return NULL;
}

static void enqueue(int slot) {
    tentry *e = &T.e[slot];
    char *p;
    size_t n = strlen(e->path);
    if (e->pending) return;
    p = (char *)malloc(n + 1);
    if (!p) return;
    memcpy(p, e->path, n + 1);
    pthread_mutex_lock(&T.mu);
    if (T.nreq < MAX_TEX) {
        memset(&T.req[T.nreq], 0, sizeof T.req[T.nreq]);
        T.req[T.nreq].slot = slot;
        T.req[T.nreq].path = p;
        T.req[T.nreq].cutout = e->cutout;
        T.req[T.nreq].key = e->key;
        T.nreq++;
        e->pending = 1;
        pthread_cond_signal(&T.cv);
    } else {
        free(p);
    }
    pthread_mutex_unlock(&T.mu);
}

/* ------------------------------------------------------------------ GPU textures */

/* Pixel-art friendly: crisp texels when magnified, smooth (mipmapped) when minified; UVs outside
 * 0..1 repeat the image. */
static void tex_params(Texture2D *t) {
    GenTextureMipmaps(t);
    rlTextureParameters(t->id, RL_TEXTURE_MAG_FILTER, RL_TEXTURE_FILTER_NEAREST);
    rlTextureParameters(t->id, RL_TEXTURE_MIN_FILTER, t->mipmaps > 1 ? RL_TEXTURE_FILTER_MIP_LINEAR : RL_TEXTURE_FILTER_LINEAR);
    rlTextureParameters(t->id, RL_TEXTURE_WRAP_S, RL_TEXTURE_WRAP_REPEAT);
    rlTextureParameters(t->id, RL_TEXTURE_WRAP_T, RL_TEXTURE_WRAP_REPEAT);
}

/* 8 x 8 checker squares per texture repeat. */
static Texture2D make_checker(Color a, Color b) {
    Image img = GenImageChecked(64, 64, 8, 8, a, b);
    Texture2D t = LoadTextureFromImage(img);
    UnloadImage(img);
    tex_params(&t);
    return t;
}

static void drop_texture(tentry *e) {
    if (e->tex.id) UnloadTexture(e->tex);
    memset(&e->tex, 0, sizeof e->tex);
}

void tex_init(void) {
    memset(&T, 0, sizeof T);
    pthread_mutex_init(&T.mu, NULL);
    pthread_cond_init(&T.cv, NULL);
    T.started = pthread_create(&T.thread, NULL, loader_main, NULL) == 0;
    T.checker_missing = make_checker((Color){236, 0, 236, 255}, (Color){40, 0, 44, 255});
    T.checker_unbaked = make_checker((Color){150, 152, 156, 255}, (Color){108, 110, 114, 255});
    T.ready = 1;
}

void tex_shutdown(void) {
    int i;
    if (!T.ready) return;
    pthread_mutex_lock(&T.mu);
    T.quit = 1;
    pthread_cond_broadcast(&T.cv);
    pthread_mutex_unlock(&T.mu);
    if (T.started) pthread_join(T.thread, NULL);
    for (i = 0; i < T.nreq; i++) free(T.req[i].path);
    for (i = 0; i < T.ndone; i++) {
        UnloadImage(T.done[i].img);
        free(T.done[i].path);
    }
    for (i = 0; i < T.n; i++) {
        drop_texture(&T.e[i]);
        free(T.e[i].path);
    }
    UnloadTexture(T.checker_missing);
    UnloadTexture(T.checker_unbaked);
    pthread_mutex_destroy(&T.mu);
    pthread_cond_destroy(&T.cv);
    T.ready = 0;
}

/* Look at one file: gone, unchanged, or new/changed (then load it). */
static int check(int slot) {
    tentry *e = &T.e[slot];
    stamp st;
    int old = e->state;
    if (e->pending) return 0;
    if (!stat_file(e->path, &st)) {
        drop_texture(e);
        e->has_stamp = 0;
        e->retries = 0;
        e->state = e->baked ? TEX_UNBAKED : TEX_MISSING;
        return e->state != old;
    }
    if (e->has_stamp && same_stamp(&st, &e->st)) return 0;
    if (!e->tex.id) e->state = TEX_LOADING;
    enqueue(slot);
    return e->state != old;
}

int tex_acquire(const char *path, int baked, int cutout, int key) {
    int i;
    if (!T.ready || !path || !*path) return -1;
    cutout = cutout != 0;
    for (i = 0; i < T.n; i++)
        if (T.e[i].baked == baked && T.e[i].cutout == cutout && T.e[i].key == key && !strcmp(T.e[i].path, path)) {
            T.e[i].used = T.now;
            if (!T.e[i].tex.id && !T.e[i].pending && T.e[i].state != TEX_MISSING && T.e[i].state != TEX_UNBAKED) check(i);
            return i;
        }
    if (T.n == MAX_TEX) return -1;
    i = T.n++;
    memset(&T.e[i], 0, sizeof T.e[i]);
    T.e[i].path = (char *)malloc(strlen(path) + 1);
    if (!T.e[i].path) {
        T.n--;
        return -1;
    }
    strcpy(T.e[i].path, path);
    T.e[i].baked = baked;
    T.e[i].cutout = cutout;
    T.e[i].key = key;
    T.e[i].state = TEX_LOADING;
    T.e[i].used = T.now;
    check(i);
    return i;
}

int tex_poll(double now) {
    tjob got[MAX_TEX];
    int ngot, i, changed = 0;
    T.now = now;
    if (!T.ready) return 0;
    pthread_mutex_lock(&T.mu);
    ngot = T.ndone;
    memcpy(got, T.done, sizeof(tjob) * (size_t)ngot);
    T.ndone = 0;
    pthread_mutex_unlock(&T.mu);
    for (i = 0; i < ngot; i++) {
        tentry *e = &T.e[got[i].slot];
        e->pending = 0;
        if (got[i].ok) {
            Texture2D t = LoadTextureFromImage(got[i].img);
            if (t.id) {
                tex_params(&t);
                drop_texture(e);
                e->tex = t;
                e->st = got[i].st;
                e->has_stamp = 1;
                e->retries = 0;
                e->state = TEX_OK;
                e->err[0] = 0;
            }
        } else if (e->retries < RETRIES) { /* perhaps caught mid-write: look again at the next poll */
            e->retries++;
            e->has_stamp = 0;
        } else {
            drop_texture(e);
            e->st = got[i].st;
            e->has_stamp = 1;
            e->state = TEX_BAD;
            snprintf(e->err, sizeof e->err, "%s", got[i].err);
        }
        UnloadImage(got[i].img);
        free(got[i].path);
        changed = 1;
    }
    if (now >= T.next_poll) {
        T.next_poll = now + POLL_INTERVAL;
        for (i = 0; i < T.n; i++) {
            tentry *e = &T.e[i];
            if (now - e->used <= RECENT) changed |= check(i);
            else if (now - e->used > EVICT && e->tex.id && !e->pending) { /* reloaded when drawn again */
                drop_texture(e);
                e->has_stamp = 0;
                e->state = TEX_LOADING;
            }
        }
    }
    return changed;
}

int tex_busy(void) {
    int i;
    for (i = 0; i < T.n; i++)
        if (T.now - T.e[i].used <= RECENT && (T.e[i].pending || T.e[i].state == TEX_LOADING)) return 1;
    return 0;
}

Texture2D tex_texture(int slot) {
    tentry *e;
    if (slot < 0 || slot >= T.n) return T.checker_missing;
    e = &T.e[slot];
    e->used = T.now;
    if (e->tex.id) return e->tex; /* also while a newer version loads */
    if (e->state == TEX_UNBAKED || e->state == TEX_LOADING) return T.checker_unbaked;
    return T.checker_missing;
}

int tex_state(int slot) {
    if (slot < 0 || slot >= T.n) return TEX_MISSING;
    if (T.e[slot].state == TEX_LOADING && T.e[slot].tex.id) return TEX_OK;
    return T.e[slot].state;
}

const char *tex_error(int slot) { return slot >= 0 && slot < T.n ? T.e[slot].err : ""; }

int tex_size(int slot, int *w, int *h) {
    if (slot < 0 || slot >= T.n || !T.e[slot].tex.id) return 0;
    *w = T.e[slot].tex.width;
    *h = T.e[slot].tex.height;
    return 1;
}
