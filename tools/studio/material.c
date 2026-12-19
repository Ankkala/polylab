/* Polylab Studio's material view: a window onto a material file (.plobmat). The parameters and the
 * nodes on the left, the material's contact sheet (tools/matview.c, as `plob mat render` draws it)
 * on the right, evaluated again whenever the file changes.
 *
 * The parameters with a range are sliders that edit the text: dragging one rewrites the value in
 * its `param` line and saves the file, so the file stays the source of truth and an agent or an
 * editor sees the same value. Clicking a node shows that node by itself (as `--node`). */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "studio.h"

#include "render.h"
#include "rlgl.h"

#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int mat_sheet(const plob_mat *m, const char *file, const char *node, int cw, int chh, int cap, int nthreads, rn_image *out, double *times,
              char *err, size_t errlen); /* tools/matview.c */
int mat_cpus(void);                       /* tools/matpreview.c */

#define SHEET_CAP 768     /* the evaluated grid's long side, texels: quick enough to follow a slider */
#define WRITE_EVERY 0.12  /* seconds between saves while a slider moves */

/* ------------------------------------------------------------------ the worker */

typedef struct mworker {
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int quit;
    /* the request: the file's text and the node to show ("" for the material) */
    int req_gen, busy;
    char *req_text;
    size_t req_len;
    char req_node[128];
    const char *path;
    /* the latest result */
    int res_gen;
    rn_image res_img;
    char res_err[600];
    double res_times[4];
} mworker;

static void *worker_main(void *arg) {
    mworker *w = (mworker *)arg;
    int done_gen = 0;
    pthread_mutex_lock(&w->mu);
    while (!w->quit) {
        char *text, node[128];
        size_t len;
        int gen, k;
        plob_mat *m;
        rn_image img;
        char err[600];
        double times[4] = {0, 0, 0, 0};
        if (w->req_gen == done_gen) {
            pthread_cond_wait(&w->cv, &w->mu);
            continue;
        }
        gen = w->req_gen;
        len = w->req_len;
        text = (char *)malloc(len + 1);
        if (!text) break;
        memcpy(text, w->req_text, len);
        snprintf(node, sizeof node, "%s", w->req_node);
        w->busy = 1;
        pthread_mutex_unlock(&w->mu);

        memset(&img, 0, sizeof img);
        err[0] = 0;
        m = plob_mat_load(text, len, w->path);
        if (!plob_mat_ok(m)) {
            for (k = 0; k < plob_mat_diag_count(m); k++)
                if (plob_mat_diag(m, k)->severity == PLOB_ERROR) {
                    snprintf(err, sizeof err, "line %d: %s", plob_mat_diag(m, k)->line, plob_mat_diag(m, k)->message);
                    break;
                }
        } else
            mat_sheet(m, w->path, node[0] ? node : NULL, 480, 400, SHEET_CAP, mat_cpus(), &img, times, err, sizeof err);
        plob_mat_free(m);
        free(text);

        pthread_mutex_lock(&w->mu);
        w->busy = 0;
        done_gen = gen;
        free(w->res_img.rgb);
        w->res_img = img;
        memcpy(w->res_times, times, sizeof times);
        snprintf(w->res_err, sizeof w->res_err, "%s", err);
        w->res_gen = gen;
    }
    pthread_mutex_unlock(&w->mu);
    return NULL;
}

static void worker_post(mworker *w, const char *text, size_t len, const char *node) {
    pthread_mutex_lock(&w->mu);
    free(w->req_text);
    w->req_text = (char *)malloc(len + 1);
    if (w->req_text) {
        memcpy(w->req_text, text, len);
        w->req_text[len] = 0;
        w->req_len = len;
        snprintf(w->req_node, sizeof w->req_node, "%s", node);
        w->req_gen++;
        pthread_cond_signal(&w->cv);
    }
    pthread_mutex_unlock(&w->mu);
}

/* ------------------------------------------------------------------ the file */

typedef struct mfile {
    const char *path;
    char *text;
    size_t len;
    long long mtime_ns, size;
    double last_check;
    plob_mat *m;          /* the parsed file, for the parameters, the nodes and the diagnostics */
} mfile;

static int file_stamp(const char *path, long long *ns, long long *size) {
    struct stat sb;
    if (stat(path, &sb) != 0) return 0;
#if defined(__APPLE__)
    *ns = (long long)sb.st_mtimespec.tv_sec * 1000000000LL + sb.st_mtimespec.tv_nsec;
#else
    *ns = (long long)sb.st_mtim.tv_sec * 1000000000LL + sb.st_mtim.tv_nsec;
#endif
    *size = (long long)sb.st_size;
    return 1;
}

/* Read the file if it changed; 1 when its text is new. */
static int file_poll(mfile *f, double now) {
    long long ns, size;
    FILE *fp;
    char *t;
    long n;
    if (now - f->last_check < 0.25 && f->text) return 0;
    f->last_check = now;
    if (!file_stamp(f->path, &ns, &size) || (f->text && ns == f->mtime_ns && size == f->size)) return 0;
    fp = fopen(f->path, "rb");
    if (!fp) return 0;
    fseek(fp, 0, SEEK_END);
    n = ftell(fp);
    fseek(fp, 0, SEEK_SET);
    t = (char *)malloc((size_t)(n > 0 ? n : 0) + 1);
    if (!t || (n > 0 && fread(t, 1, (size_t)n, fp) != (size_t)n)) {
        fclose(fp);
        free(t);
        return 0;
    }
    fclose(fp);
    t[n] = 0;
    f->mtime_ns = ns;
    f->size = size;
    if (f->text && f->len == (size_t)n && !memcmp(f->text, t, (size_t)n)) { /* touched, not changed */
        free(t);
        return 0;
    }
    free(f->text);
    f->text = t;
    f->len = (size_t)n;
    plob_mat_free(f->m);
    f->m = plob_mat_load(f->text, f->len, f->path);
    return 1;
}

/* The text with `param name = ...`'s value replaced by num; NULL if the line isn't found. The
 * value runs to a comma at depth 0, a comment or the end of the line. */
static char *set_param_text(const char *text, size_t len, const char *name, const char *num, size_t *outlen) {
    size_t i = 0, nl = strlen(name);
    while (i < len) {
        size_t ls = i, le = i, p;
        while (le < len && text[le] != '\n') le++;
        p = ls;
        while (p < le && (text[p] == ' ' || text[p] == '\t')) p++;
        if (le - p > 6 && !strncmp(text + p, "param", 5) && (text[p + 5] == ' ' || text[p + 5] == '\t')) {
            p += 5;
            while (p < le && (text[p] == ' ' || text[p] == '\t')) p++;
            if (le - p >= nl && !strncmp(text + p, name, nl) && (p + nl == le || !(text[p + nl] == '_' || isalnum((unsigned char)text[p + nl])))) {
                size_t vs, ve;
                int depth = 0;
                p += nl;
                while (p < le && (text[p] == ' ' || text[p] == '\t')) p++;
                if (p < le && text[p] == '=') {
                    char *out;
                    size_t n;
                    vs = p + 1;
                    while (vs < le && (text[vs] == ' ' || text[vs] == '\t')) vs++;
                    for (ve = vs; ve < le; ve++) {
                        char ch = text[ve];
                        if (ch == '(' || ch == '[' || ch == '{') depth++;
                        else if (ch == ')' || ch == ']' || ch == '}') depth--;
                        else if ((ch == ',' && depth == 0) || ch == '#') break;
                    }
                    while (ve > vs && (text[ve - 1] == ' ' || text[ve - 1] == '\t')) ve--;
                    n = strlen(num);
                    out = (char *)malloc(len - (ve - vs) + n + 1);
                    if (!out) return NULL;
                    memcpy(out, text, vs);
                    memcpy(out + vs, num, n);
                    memcpy(out + vs + n, text + ve, len - ve);
                    *outlen = len - (ve - vs) + n;
                    out[*outlen] = 0;
                    return out;
                }
            }
        }
        i = le + 1;
    }
    return NULL;
}

static int write_file(const char *path, const char *text, size_t len) {
    FILE *f = fopen(path, "wb");
    int ok = f && fwrite(text, 1, len, f) == len;
    if (f && fclose(f) != 0) ok = 0;
    return ok;
}

/* ------------------------------------------------------------------ the window */

typedef struct mview {
    mfile file;
    mworker w;
    int node;              /* 0: the material; k: node k - 1 */
    int shown_gen;         /* the result on screen */
    Texture2D tex;
    int tex_w, tex_h;
    char err[600];
    double times[4];
    int drag;              /* the param being dragged + 1, or 0 */
    double drag_value, last_write;
    int dirty;             /* a dragged value not written yet */
    float pane_w;
} mview;

static const char *node_name(const mview *v) {
    if (v->node <= 0 || !v->file.m || v->node > plob_mat_node_count(v->file.m)) return "";
    return plob_mat_node_name(v->file.m, v->node - 1);
}

static void post(mview *v) { worker_post(&v->w, v->file.text, v->file.len, node_name(v)); }

/* decimals for a slider over lo .. hi: about 1/500 of the range */
static int slider_decimals(double lo, double hi) {
    double step = (hi - lo) / 500;
    int d = 0;
    while (d < 6 && step < 1) {
        step *= 10;
        d++;
    }
    return d;
}

/* Write a dragged value into the file (and show it at once). */
static void commit_value(mview *v, int pi, double value, double now) {
    plob_mat_param pp = plob_mat_param_get(v->file.m, pi);
    size_t n;
    char name[128], num[64], *t;
    int dec = pp.has_range ? slider_decimals(pp.range[0], pp.range[1]) : 4;
    snprintf(name, sizeof name, "%s", pp.name);
    if (pp.is_switch) snprintf(num, sizeof num, "%s", value != 0 ? "true" : "false");
    else {
        snprintf(num, sizeof num, "%.*f", dec, value);
        if (num[0] == '-' && atof(num) == 0) snprintf(num, sizeof num, "%.*f", dec, 0.0);
    }
    t = set_param_text(v->file.text, v->file.len, name, num, &n);
    if (!t) return;
    if (write_file(v->file.path, t, n)) {
        free(v->file.text);
        v->file.text = t;
        v->file.len = n;
        file_stamp(v->file.path, &v->file.mtime_ns, &v->file.size);
        plob_mat_free(v->file.m);
        v->file.m = plob_mat_load(v->file.text, v->file.len, v->file.path);
        post(v);
    } else free(t);
    v->last_write = now;
    v->dirty = 0;
}

static void section(const char *title, float x, float *y, float w) {
    *y += 10;
    ui_text(FONT_SMALL, title, x, *y, TH.dim);
    *y += ui_size(FONT_SMALL) + 6;
    DrawRectangleRec((Rectangle){x, *y - 3, w, 1}, TH.border);
}

/* The left pane: the file, its parameters (sliders for numbers with a range, a box for switches,
 * a swatch for colors), its nodes, its errors. Returns a clicked node (+1), or 0. */
static int draw_pane(mview *v, Rectangle r, double now) {
    float x = r.x + 18, y = r.y + 14, w = r.width - 36, lh = ui_size(FONT_UI) + 10;
    const char *slash = strrchr(v->file.path, '/');
    Vector2 mp = GetMousePosition();
    int clicked = 0, k, n;
    plob_mat *m = v->file.m;
    char buf[300];
    ui_panel(r, TH.panel, TH.border);
    ui_text(FONT_TITLE, slash ? slash + 1 : v->file.path, x, y, TH.text);
    y += ui_size(FONT_TITLE) + 6;
    if (m && plob_mat_ok(m)) {
        plob_mat_info in = plob_mat_get_info(m);
        snprintf(buf, sizeof buf, "'%s'  tile %g x %g m  texel %g mm", in.name, in.tile[0], in.tile[1], in.texel * 1000);
        ui_text_fit(FONT_SMALL, buf, x, y, w, TH.dim);
    } else ui_text(FONT_SMALL, m ? "errors" : "loading", x, y, m ? TH.error : TH.dim);
    y += ui_size(FONT_SMALL) + 8;
    if (!m) return 0;

    n = plob_mat_param_count(m);
    if (n) section("PARAMS", x, &y, w);
    for (k = 0; k < n; k++) {
        plob_mat_param pp = plob_mat_param_get(m, k);
        ui_text(FONT_MONO, pp.name, x, y, TH.text);
        if (pp.is_switch) {
            Rectangle box = {x + w - 18, y + 2, 16, 16};
            ui_panel(box, pp.value[0] != 0 ? TH.accent : TH.panel_alt, TH.border);
            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, box)) commit_value(v, k, pp.value[0] != 0 ? 0 : 1, now);
            y += lh;
            continue;
        }
        if (pp.ncomp == 3) {
            Color c = {(unsigned char)(fmin(1, fmax(0, pow(pp.value[0], 1 / 2.2))) * 255), (unsigned char)(fmin(1, fmax(0, pow(pp.value[1], 1 / 2.2))) * 255),
                       (unsigned char)(fmin(1, fmax(0, pow(pp.value[2], 1 / 2.2))) * 255), 255};
            DrawRectangleRec((Rectangle){x + w - 40, y + 2, 40, 16}, c);
            y += lh;
            continue;
        }
        if (pp.has_range) snprintf(buf, sizeof buf, "%.*f", slider_decimals(pp.range[0], pp.range[1]), v->drag == k + 1 ? v->drag_value : pp.value[0]);
        else snprintf(buf, sizeof buf, "%g", pp.value[0]);
        ui_text(FONT_MONO, buf, x + w - ui_measure(FONT_MONO, buf), y, TH.text);
        y += lh - 4;
        if (pp.has_range) {
            Rectangle track = {x, y + 4, w, 4};
            double val = v->drag == k + 1 ? v->drag_value : pp.value[0];
            float t = (float)((val - pp.range[0]) / (pp.range[1] - pp.range[0]));
            Rectangle hit = {x - 6, y - 4, w + 12, 20};
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            DrawRectangleRec(track, TH.panel_alt);
            DrawRectangleRec((Rectangle){x, y + 4, w * t, 4}, TH.accent);
            DrawCircleV((Vector2){x + w * t, y + 6}, 7, v->drag == k + 1 ? TH.accent : TH.text);
            if (!v->drag && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, hit)) v->drag = k + 1;
            if (v->drag == k + 1) {
                int dec = slider_decimals(pp.range[0], pp.range[1]);
                double nv = pp.range[0] + (pp.range[1] - pp.range[0]) * fmin(1, fmax(0, (mp.x - x) / w)), sc = pow(10, dec);
                nv = round(nv * sc) / sc;
                if (nv != v->drag_value) {
                    v->drag_value = nv;
                    v->dirty = 1;
                }
                if (v->dirty && now - v->last_write >= WRITE_EVERY) commit_value(v, k, v->drag_value, now);
                if (!IsMouseButtonDown(MOUSE_BUTTON_LEFT)) {
                    if (v->dirty) commit_value(v, k, v->drag_value, now);
                    v->drag = 0;
                }
            } else if (!v->drag) v->drag_value = pp.value[0];
            y += 22;
        } else y += 6;
    }

    section("NODES", x, &y, w);
    for (k = 0; k <= plob_mat_node_count(m); k++) {
        Rectangle row = {r.x + 1, y - 3, r.width - 2, lh};
        const char *label = k == 0 ? "the material" : plob_mat_node_name(m, k - 1);
        int hover = CheckCollisionPointRec(mp, row);
        if (k == v->node) DrawRectangleRec(row, TH.accent_bg);
        else if (hover) DrawRectangleRec(row, TH.hover);
        ui_text(k ? FONT_MONO : FONT_UI, label, x, y, k == v->node ? TH.text : k ? TH.text : TH.dim);
        if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !v->drag) clicked = k + 1;
        y += lh;
        if (y > r.y + r.height - 60) break;
    }

    for (k = 0; k < plob_mat_diag_count(m); k++) {
        const plob_diag *d = plob_mat_diag(m, k);
        int starts[6], lens[6], nl, j;
        if (k == 0) section("DIAGNOSTICS", x, &y, w);
        snprintf(buf, sizeof buf, "line %d: %s", d->line, d->message);
        nl = ui_wrap(FONT_SMALL, buf, w, starts, lens, 6);
        for (j = 0; j < nl; j++) {
            ui_text_n(FONT_SMALL, buf + starts[j], lens[j], x, y, d->severity == PLOB_ERROR ? TH.error : d->severity == PLOB_WARNING ? TH.warning : TH.dim);
            y += ui_size(FONT_SMALL) + 3;
        }
        y += 4;
    }
    return clicked;
}

int material_main(const char *path, const char *screenshot, int step, int win_w, int win_h, double wait) {
    mview v;
    double t_start, t_ready = 0;
    int exit_code = 0, frames_ready = 0;
    float dpi;
    memset(&v, 0, sizeof v);
    v.file.path = path;
    v.w.path = path;
    v.node = step > 0 ? step : 0;
    v.pane_w = 360;
    pthread_mutex_init(&v.w.mu, NULL);
    pthread_cond_init(&v.w.cv, NULL);
    if (pthread_create(&v.w.th, NULL, worker_main, &v.w) != 0) {
        fprintf(stderr, "plob-studio: can't start a thread\n");
        return 1;
    }
    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIGHDPI | FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    {
        char title[512];
        const char *slash = strrchr(path, '/');
        snprintf(title, sizeof title, "%s \xe2\x80\x94 Polylab Studio", slash ? slash + 1 : path);
        InitWindow(win_w, win_h, title);
    }
    if (!IsWindowReady()) {
        fprintf(stderr, "plob-studio: cannot open a window (is a display available and awake?)\n");
        return 1;
    }
    SetWindowMinSize(720, 420);
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);
    dpi = GetWindowScaleDPI().x;
    ui_init(dpi);
    t_start = GetTime();

    while (!WindowShouldClose()) {
        double now = GetTime();
        Rectangle pane, view;
        int clicked, sw = GetScreenWidth(), sh = GetScreenHeight(), gen;
        if (file_poll(&v.file, now)) post(&v);
        /* a new sheet from the worker */
        pthread_mutex_lock(&v.w.mu);
        gen = v.w.res_gen;
        if (gen != v.shown_gen) {
            snprintf(v.err, sizeof v.err, "%s", v.w.res_err);
            memcpy(v.times, v.w.res_times, sizeof v.times);
            if (v.w.res_img.rgb) {
                Image im = {0};
                im.data = v.w.res_img.rgb;
                im.width = v.w.res_img.w;
                im.height = v.w.res_img.h;
                im.mipmaps = 1;
                im.format = PIXELFORMAT_UNCOMPRESSED_R8G8B8;
                if (v.tex.id) UnloadTexture(v.tex);
                v.tex = LoadTextureFromImage(im);
                GenTextureMipmaps(&v.tex);
                SetTextureFilter(v.tex, TEXTURE_FILTER_TRILINEAR);
                v.tex_w = im.width;
                v.tex_h = im.height;
                free(v.w.res_img.rgb);
                memset(&v.w.res_img, 0, sizeof v.w.res_img);
            }
            v.shown_gen = gen;
        }
        pthread_mutex_unlock(&v.w.mu);

        if (!screenshot && v.file.m) { /* keys: j/k or the arrows walk the nodes */
            int n = plob_mat_node_count(v.file.m);
            if ((IsKeyPressed(KEY_J) || IsKeyPressed(KEY_DOWN)) && v.node < n) {
                v.node++;
                post(&v);
            }
            if ((IsKeyPressed(KEY_K) || IsKeyPressed(KEY_UP)) && v.node > 0) {
                v.node--;
                post(&v);
            }
            if (IsKeyPressed(KEY_Q) && (IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_LEFT_CONTROL))) break;
        }

        pane = (Rectangle){0, 0, v.pane_w, (float)sh - 28};
        view = (Rectangle){v.pane_w, 0, (float)sw - v.pane_w, (float)sh - 28};
        BeginDrawing();
        ClearBackground(TH.bg);
        DrawRectangleGradientV((int)view.x, (int)view.y, (int)view.width, (int)view.height, TH.view_top, TH.view_bottom);
        if (v.tex.id) { /* the sheet, fitted */
            float s = fminf((view.width - 24) / v.tex_w, (view.height - 24) / v.tex_h), dw = v.tex_w * s, dh = v.tex_h * s;
            DrawTexturePro(v.tex, (Rectangle){0, 0, (float)v.tex_w, (float)v.tex_h},
                           (Rectangle){view.x + (view.width - dw) / 2, view.y + (view.height - dh) / 2, dw, dh}, (Vector2){0, 0}, 0, WHITE);
        }
        if (v.err[0]) {
            Rectangle box = {view.x + 20, view.y + 20, view.width - 40, ui_size(FONT_UI) + 20};
            ui_panel(box, TH.error_bg, TH.error);
            ui_text_fit(FONT_UI, v.err, box.x + 10, box.y + 10, box.width - 20, TH.error);
        }
        clicked = draw_pane(&v, pane, now);
        if (clicked) {
            v.node = clicked - 1;
            post(&v);
        }
        { /* the status bar */
            char buf[300];
            int busy;
            pthread_mutex_lock(&v.w.mu);
            busy = v.w.busy || v.w.req_gen != v.w.res_gen;
            pthread_mutex_unlock(&v.w.mu);
            DrawRectangle(0, sh - 28, sw, 28, TH.panel);
            DrawRectangle(0, sh - 28, sw, 1, TH.border);
            if (v.times[2] > 0)
                snprintf(buf, sizeof buf, "%s   evaluated %d x %d in %.2f s, drawn in %.2f s%s   drag a slider to edit the file; click a node to see it",
                         v.node ? node_name(&v) : "the material", (int)v.times[2], (int)v.times[3], v.times[0], v.times[1], busy ? "   (updating)" : "");
            else snprintf(buf, sizeof buf, "%s", busy ? "evaluating..." : "");
            ui_text_fit(FONT_SMALL, buf, 12, (float)sh - 21, (float)sw - 24, TH.dim);
        }
        if (screenshot) {
            int ready;
            pthread_mutex_lock(&v.w.mu);
            ready = v.file.text && !v.w.busy && v.w.req_gen == v.w.res_gen && v.w.res_gen == v.shown_gen && v.shown_gen > 0;
            pthread_mutex_unlock(&v.w.mu);
            if (ready && !t_ready) t_ready = now;
            if (ready && now - t_ready >= wait && ++frames_ready >= 3) {
                Image img;
                rlDrawRenderBatchActive(); /* what was drawn so far, onto the screen */
                img = LoadImageFromScreen();
                if (!ExportImage(img, screenshot)) exit_code = 1;
                UnloadImage(img);
                EndDrawing();
                break;
            }
            if (now - t_start > 60) {
                fprintf(stderr, "plob-studio: timed out waiting for the material\n");
                exit_code = 1;
                EndDrawing();
                break;
            }
        }
        EndDrawing();
    }

    pthread_mutex_lock(&v.w.mu);
    v.w.quit = 1;
    pthread_cond_signal(&v.w.cv);
    pthread_mutex_unlock(&v.w.mu);
    pthread_join(v.w.th, NULL);
    free(v.w.req_text);
    free(v.w.res_img.rgb);
    free(v.file.text);
    plob_mat_free(v.file.m);
    if (v.tex.id) UnloadTexture(v.tex);
    ui_shutdown();
    CloseWindow();
    return exit_code;
}
