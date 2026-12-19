/* Polylab Studio's material view: a window onto a material file (.plobmat), for looking at it, not
 * editing it. The file's code on the left: select a `let` (or a field of a generator, such as
 * `b.mortar`) to see that node by itself, or the `output` line for the material. On the right,
 * the material's contact sheet (tools/matview.c, as `plob mat render` draws it), with controls
 * above it for the lighting of the views: the time of day, overcast, exposure, and the angle of
 * the studio and raking lights. The file is watched: edit it anywhere and the view follows.
 *
 * The params can be tried out: sliders (and boxes for switches) above the code change them for
 * the preview only. Nothing is saved; to keep a value, write it in the file. A tried value ends
 * when the file's own value for that param changes. */
#if defined(__APPLE__)
#define _DARWIN_C_SOURCE 1
#elif !defined(_WIN32)
#define _POSIX_C_SOURCE 200809L
#endif

#include "studio.h"

#include "matview.h"
#include "rlgl.h"

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#define CAP_FULL 768      /* the evaluated grid's long side, texels */
#define CAP_DRAG 384      /* while a lighting slider moves */
#define MAX_FIELDS 16
#define MAX_TRY 32

typedef struct ptry {      /* a param's value being tried in the preview (not saved) */
    char name[64];
    int nc;
    double v[3];
    double file_v[3];      /* the file's value when the trying began */
} ptry;

/* ------------------------------------------------------------------ the worker */

typedef struct mreq {
    char *text;
    size_t len;
    char node[160];       /* "" for the material */
    mat_light light;
    int cap;
    int ntry;
    ptry tries[MAX_TRY];
} mreq;

typedef struct mworker {
    pthread_t th;
    pthread_mutex_t mu;
    pthread_cond_t cv;
    int quit;
    const char *path;
    int req_gen, busy;
    mreq req;
    int res_gen;          /* the latest result */
    rn_image res_img;
    char res_err[600];
    double res_times[4];
} mworker;

static void *worker_main(void *arg) {
    mworker *w = (mworker *)arg;
    int done_gen = 0;
    pthread_mutex_lock(&w->mu);
    while (!w->quit) {
        mreq q;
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
        q = w->req;
        q.text = (char *)malloc(w->req.len + 1);
        if (!q.text) break;
        memcpy(q.text, w->req.text, w->req.len + 1);
        w->busy = 1;
        pthread_mutex_unlock(&w->mu);

        memset(&img, 0, sizeof img);
        err[0] = 0;
        m = plob_mat_load(q.text, q.len, w->path);
        for (k = 0; plob_mat_ok(m) && k < q.ntry; k++) { /* the values being tried */
            char e2[200];
            plob_mat_set_param(m, q.tries[k].name, q.tries[k].v, q.tries[k].nc, e2, sizeof e2);
        }
        if (!plob_mat_ok(m)) {
            for (k = 0; k < plob_mat_diag_count(m); k++)
                if (plob_mat_diag(m, k)->severity == PLOB_ERROR) {
                    snprintf(err, sizeof err, "line %d: %s", plob_mat_diag(m, k)->line, plob_mat_diag(m, k)->message);
                    break;
                }
        } else
            mat_sheet(m, w->path, q.node[0] ? q.node : NULL, -1, &q.light, 480, 400, q.cap, mat_cpus(), &img, times, err, sizeof err);
        plob_mat_free(m);
        free(q.text);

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

/* ------------------------------------------------------------------ the file and its rows */

typedef struct crow {      /* a line of the file */
    int start, len;        /* bytes of the text */
    int kind;              /* 0 plain, 1 the output (the material), 2 a field `let`, 3 a generator's record */
    char name[128];        /* the let's name */
    int nfields;
    char fields[MAX_FIELDS][32];
    int sev;               /* the worst diagnostic on the line, or -1 */
} crow;

typedef struct mview {
    const char *path;
    char *text;
    size_t len;
    long long mtime_ns, size;
    double last_check;
    plob_mat *m;           /* the parsed file: its nodes and diagnostics */
    crow *rows;
    int nrows;
    int sel;               /* the selected row (kind 1, 2 or 3), or -1 */
    int field;             /* of a record row */
    float scroll;
    int follow;            /* scroll the selection into view */
    mat_light light;
    int drag;              /* the slider being dragged: lighting 1..4, params 100 + 3 * param + component */
    int ntry;              /* params being tried */
    ptry tries[MAX_TRY];
    int tries_changed;
    mworker w;
    int posted_gen, shown_gen;
    Texture2D tex;
    int tex_w, tex_h;
    char err[600];
    double times[4];
} mview;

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

/* The rows: lines, which of them start a `let` that is a node (or a record of nodes) or the output,
 * and the diagnostics on them. */
static void build_rows(mview *v) {
    int i, k, n = 1;
    size_t p;
    for (p = 0; p < v->len; p++) n += v->text[p] == '\n';
    free(v->rows);
    v->rows = (crow *)calloc((size_t)n, sizeof(crow));
    v->nrows = 0;
    if (!v->rows) return;
    for (p = 0; p <= v->len;) {
        crow *r = &v->rows[v->nrows++];
        size_t e = p, q;
        while (e < v->len && v->text[e] != '\n') e++;
        r->start = (int)p;
        r->len = (int)(e - p);
        r->sev = -1;
        q = p;
        while (q < e && (v->text[q] == ' ' || v->text[q] == '\t')) q++;
        if (e - q >= 6 && !strncmp(v->text + q, "output", 6) && (e - q == 6 || v->text[q + 6] == ' ')) r->kind = 1;
        else if (e - q > 4 && !strncmp(v->text + q, "let ", 4) && v->m) {
            size_t a = q + 4, b;
            while (a < e && v->text[a] == ' ') a++;
            b = a;
            while (b < e && (v->text[b] == '_' || (v->text[b] >= 'a' && v->text[b] <= 'z') || (v->text[b] >= 'A' && v->text[b] <= 'Z') ||
                             (v->text[b] >= '0' && v->text[b] <= '9')))
                b++;
            snprintf(r->name, sizeof r->name, "%.*s", (int)(b - a), v->text + a);
            for (k = 0; k < plob_mat_node_count(v->m); k++) {
                const char *nn = plob_mat_node_name(v->m, k);
                size_t ln = strlen(r->name);
                if (!strcmp(nn, r->name)) r->kind = 2;
                else if (!strncmp(nn, r->name, ln) && nn[ln] == '.' && r->nfields < MAX_FIELDS) {
                    r->kind = 3;
                    snprintf(r->fields[r->nfields++], sizeof r->fields[0], "%s", nn + ln + 1);
                }
            }
        }
        p = e + 1;
    }
    for (i = 0; v->m && i < plob_mat_diag_count(v->m); i++) {
        const plob_diag *d = plob_mat_diag(v->m, i);
        if (d->line >= 1 && d->line <= v->nrows && (int)d->severity > v->rows[d->line - 1].sev) v->rows[d->line - 1].sev = (int)d->severity;
    }
}

/* the node a row (and field) shows: "" for the material */
static void row_node(const mview *v, char *out, size_t n) {
    const crow *r = v->sel >= 0 && v->sel < v->nrows ? &v->rows[v->sel] : NULL;
    if (!r || r->kind == 1) snprintf(out, n, "%s", "");
    else if (r->kind == 2) snprintf(out, n, "%s", r->name);
    else snprintf(out, n, "%s.%s", r->name, r->fields[v->field < r->nfields ? v->field : 0]);
}

static void post(mview *v, int cap) {
    mworker *w = &v->w;
    pthread_mutex_lock(&w->mu);
    free(w->req.text);
    w->req.text = (char *)malloc(v->len + 1);
    if (w->req.text) {
        memcpy(w->req.text, v->text, v->len);
        w->req.text[v->len] = 0;
        w->req.len = v->len;
        row_node(v, w->req.node, sizeof w->req.node);
        w->req.light = v->light;
        w->req.cap = cap;
        w->req.ntry = v->ntry;
        memcpy(w->req.tries, v->tries, sizeof(ptry) * (size_t)v->ntry);
        v->posted_gen = ++w->req_gen;
        pthread_cond_signal(&w->cv);
    }
    pthread_mutex_unlock(&w->mu);
}

/* Read the file if it changed; keep the selection on the same node if it still exists. 1 when new. */
static int file_poll(mview *v, double now) {
    long long ns, size;
    FILE *fp;
    char *t, keep[160];
    long n;
    int i, k;
    if (v->text && now - v->last_check < 0.25) return 0;
    v->last_check = now;
    if (!file_stamp(v->path, &ns, &size) || (v->text && ns == v->mtime_ns && size == v->size)) return 0;
    fp = fopen(v->path, "rb");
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
    v->mtime_ns = ns;
    v->size = size;
    if (v->text && v->len == (size_t)n && !memcmp(v->text, t, (size_t)n)) { /* touched, not changed */
        free(t);
        return 0;
    }
    row_node(v, keep, sizeof keep);
    free(v->text);
    v->text = t;
    v->len = (size_t)n;
    plob_mat_free(v->m);
    v->m = plob_mat_load(v->text, v->len, v->path);
    build_rows(v);
    for (i = 0; i < v->ntry;) { /* a tried value ends when the file's value changes (or the param goes) */
        int keep_it = 0;
        for (k = 0; k < plob_mat_param_count(v->m); k++) {
            plob_mat_param pp = plob_mat_param_get(v->m, k);
            if (!strcmp(pp.name, v->tries[i].name))
                keep_it = pp.ncomp == v->tries[i].nc && !memcmp(pp.value, v->tries[i].file_v, sizeof(double) * (size_t)pp.ncomp);
        }
        if (keep_it) i++;
        else v->tries[i] = v->tries[--v->ntry];
    }
    v->sel = -1;
    v->field = 0;
    for (i = 0; i < v->nrows && v->sel < 0; i++) { /* the same node again, else the material */
        const crow *r = &v->rows[i];
        if (!keep[0] && r->kind == 1) v->sel = i;
        if (keep[0] && r->kind == 2 && !strcmp(r->name, keep)) v->sel = i;
        for (k = 0; keep[0] && r->kind == 3 && k < r->nfields; k++) {
            char full[160];
            snprintf(full, sizeof full, "%s.%s", r->name, r->fields[k]);
            if (!strcmp(full, keep)) v->sel = i, v->field = k;
        }
    }
    for (i = 0; i < v->nrows && v->sel < 0; i++)
        if (v->rows[i].kind == 1) v->sel = i;
    return 1;
}

/* the next selectable row after (dir 1) or before (dir -1) the selection */
static void step_sel(mview *v, int dir) {
    int i = v->sel;
    for (;;) {
        i += dir;
        if (i < 0 || i >= v->nrows) return;
        if (v->rows[i].kind) break;
    }
    v->sel = i;
    v->field = 0;
    v->follow = 1;
}

/* ------------------------------------------------------------------ drawing */

static float row_h(void) { return ui_size(FONT_MONO) + 9; }
static float chip_h(void) { return ui_size(FONT_SMALL) + 14; }

/* one source line: a keyword, the code, a trailing comment */
static void draw_code(const char *s, int n, float x, float y, float maxw) {
    int i, c = n, q = 0, k = 0, end;
    float cx = x;
    for (i = 0; i < n; i++) { /* the comment, outside strings */
        if (s[i] == '\'' || s[i] == '"') q = q == s[i] ? 0 : q ? q : s[i];
        if (s[i] == '#' && !q) {
            c = i;
            break;
        }
    }
    while (k < c && (s[k] == ' ' || s[k] == '\t')) k++;
    end = k;
    while (end < c && s[end] >= 'a' && s[end] <= 'z') end++;
    if (end > k && ((end - k == 3 && !strncmp(s + k, "let", 3)) || (end - k == 5 && !strncmp(s + k, "param", 5)) ||
                    (end - k == 5 && !strncmp(s + k, "graph", 5)) || (end - k == 6 && !strncmp(s + k, "output", 6)) ||
                    (end - k == 7 && !strncmp(s + k, "plobmat", 7)))) {
        cx += ui_text_n(FONT_MONO, s, k, cx, y, TH.text);
        cx += ui_text_n(FONT_MONO, s + k, end - k, cx, y, TH.op_attr);
        k = end;
    } else k = 0;
    if (cx - x < maxw) cx += ui_text_n(FONT_MONO, s + k, c - k, cx, y, TH.text);
    if (c < n && cx - x < maxw) ui_text_n(FONT_MONO, s + c, n - c, cx, y, TH.comment);
}

static ptry *find_try(mview *v, const char *name) {
    int i;
    for (i = 0; i < v->ntry; i++)
        if (!strcmp(v->tries[i].name, name)) return &v->tries[i];
    return NULL;
}

/* A param's value in the preview: tried, else the file's. */
static void param_value(mview *v, const plob_mat_param *pp, double *out) {
    const ptry *t = find_try(v, pp->name);
    memcpy(out, t ? t->v : pp->value, 3 * sizeof(double));
}

static void set_try(mview *v, const plob_mat_param *pp, const double *val) {
    ptry *t = find_try(v, pp->name);
    if (!t) {
        if (v->ntry == MAX_TRY) return;
        t = &v->tries[v->ntry++];
        memset(t, 0, sizeof *t);
        snprintf(t->name, sizeof t->name, "%s", pp->name);
        t->nc = pp->ncomp;
        memcpy(t->file_v, pp->value, sizeof t->file_v);
    }
    memcpy(t->v, val, sizeof t->v);
    v->tries_changed = 1;
}

static void end_try(mview *v, const char *name) {
    ptry *t = find_try(v, name);
    if (!t) return;
    *t = v->tries[--v->ntry];
    v->tries_changed = 1;
}

/* a slider's span: the param's range; else around its value (whole numbers for whole values) */
static void param_span(const plob_mat_param *pp, double *lo, double *hi, int *whole) {
    double x = pp->value[0];
    *whole = 0;
    if (pp->has_range) {
        *lo = pp->range[0];
        *hi = pp->range[1];
    } else if (x == floor(x)) {
        *whole = 1;
        *lo = x < 0 ? 2 * x : 0;
        *hi = x > 5 ? 2 * x : 10;
    } else {
        *lo = x < 0 ? 2 * x : 0;
        *hi = x > 0 ? 2 * x : 1;
    }
}

static int decimals_for(double lo, double hi) {
    double step = (hi - lo) / 500;
    int d = 0;
    while (d < 6 && step < 1) {
        step *= 10;
        d++;
    }
    return d;
}

/* a compact slider on a row: 1 while it changes the value */
static int track(mview *v, int id, Rectangle r, double *x, double lo, double hi, int whole, Color fill) {
    Vector2 mp = GetMousePosition();
    float t = (float)((*x - lo) / (hi - lo)), ty = r.y + r.height / 2 - 2;
    Rectangle hit = {r.x - 6, r.y, r.width + 12, r.height};
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    DrawRectangleRec((Rectangle){r.x, ty, r.width, 4}, TH.panel_alt);
    DrawRectangleRec((Rectangle){r.x, ty, r.width * t, 4}, fill);
    DrawCircleV((Vector2){r.x + r.width * t, ty + 2}, 6, v->drag == id ? TH.accent : TH.text);
    if (!v->drag && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, hit)) v->drag = id;
    if (v->drag == id) {
        double nv = lo + (hi - lo) * fmin(1, fmax(0, (mp.x - r.x) / r.width)), sc = pow(10, decimals_for(lo, hi));
        nv = whole ? floor(nv + 0.5) : floor(nv * sc + 0.5) / sc;
        if (nv != *x) {
            *x = nv;
            return 1;
        }
    }
    return 0;
}

/* The params, to try values in the preview. Moves *y down past them. */
static void draw_params(mview *v, float x, float *y, float w) {
    Vector2 mp = GetMousePosition();
    float lh = ui_size(FONT_MONO) + 14, namew = w * 0.3f, valw = ui_measure(FONT_MONO_SMALL, "-0.0000") + 8, resw = 18;
    int n = v->m ? plob_mat_param_count(v->m) : 0, k;
    char buf[64];
    if (!n) return;
    ui_text(FONT_SMALL, "PARAMS", x, *y, TH.dim);
    if (v->ntry) {
        const char *note = "trying values: not saved (edit the file to keep one)";
        Rectangle all = {x + w - ui_measure(FONT_SMALL, "reset all"), *y, ui_measure(FONT_SMALL, "reset all"), ui_size(FONT_SMALL)};
        int on = CheckCollisionPointRec(mp, all);
        ui_text_fit(FONT_SMALL, note, x + ui_measure(FONT_SMALL, "PARAMS") + 12, *y, w - ui_measure(FONT_SMALL, "PARAMS reset all") - 30, TH.warning);
        ui_text(FONT_SMALL, "reset all", all.x, all.y, on ? TH.text : TH.accent);
        if (on && IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            v->ntry = 0;
            v->tries_changed = 1;
        }
    }
    *y += ui_size(FONT_SMALL) + 8;
    for (k = 0; k < n; k++) {
        plob_mat_param pp = plob_mat_param_get(v->m, k);
        int tried = find_try(v, pp.name) != NULL, c;
        double val[3];
        float tx = x + namew, tw = w - namew - valw - resw - 8;
        param_value(v, &pp, val);
        ui_text_fit(FONT_MONO, pp.name, x, *y + (lh - ui_size(FONT_MONO)) / 2, namew - 8, tried ? TH.warning : TH.text);
        if (pp.is_switch) {
            Rectangle box = {tx, *y + (lh - 16) / 2, 16, 16};
            ui_panel(box, val[0] != 0 ? TH.accent : TH.panel_alt, TH.border);
            if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, box) && !v->drag) {
                val[0] = val[0] != 0 ? 0 : 1;
                set_try(v, &pp, val);
            }
            ui_text(FONT_MONO_SMALL, val[0] != 0 ? "true" : "false", tx + 24, *y + (lh - ui_size(FONT_MONO_SMALL)) / 2, TH.dim);
        } else if (pp.ncomp == 3) { /* a color: r, g, b (linear) */
            float sw = (tw - 16) / 3;
            static const Color tint[3] = {{214, 84, 84, 255}, {84, 184, 104, 255}, {84, 130, 224, 255}};
            Color sc = {(unsigned char)(pow(fmin(1, fmax(0, val[0])), 1 / 2.2) * 255), (unsigned char)(pow(fmin(1, fmax(0, val[1])), 1 / 2.2) * 255),
                        (unsigned char)(pow(fmin(1, fmax(0, val[2])), 1 / 2.2) * 255), 255};
            for (c = 0; c < 3; c++)
                if (track(v, 100 + 3 * k + c, (Rectangle){tx + c * (sw + 8), *y, sw, lh}, &val[c], 0, 1, 0, tint[c])) set_try(v, &pp, val);
            DrawRectangleRec((Rectangle){x + w - valw - resw, *y + (lh - 14) / 2, valw - 8, 14}, sc);
        } else {
            double lo, hi;
            int whole;
            param_span(&pp, &lo, &hi, &whole);
            if (track(v, 100 + 3 * k, (Rectangle){tx, *y, tw, lh}, &val[0], lo, hi, whole, tried ? TH.warning : TH.accent)) set_try(v, &pp, val);
            if (whole) snprintf(buf, sizeof buf, "%.0f", val[0]);
            else snprintf(buf, sizeof buf, "%.*f", decimals_for(lo, hi), val[0]);
            ui_text(FONT_MONO_SMALL, buf, x + w - resw - ui_measure(FONT_MONO_SMALL, buf) - 4, *y + (lh - ui_size(FONT_MONO_SMALL)) / 2,
                    tried ? TH.warning : TH.text);
        }
        if (tried) { /* back to the file's value */
            Rectangle rb = {x + w - resw + 2, *y + (lh - 16) / 2, 16, 16};
            int on = CheckCollisionPointRec(mp, rb);
            ui_text(FONT_SMALL, "x", rb.x + 4, rb.y, on ? TH.text : TH.dim);
            if (on && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && !v->drag) end_try(v, pp.name);
        }
        *y += lh;
    }
    *y += 6;
}

/* The code pane. Returns 1 when the selection changed. */
static int draw_pane(mview *v, Rectangle r) {
    float x = r.x + 16, y = r.y + 14, lh = row_h(), gut, top, total = 0, ylist;
    const char *slash = strrchr(v->path, '/');
    Vector2 mp = GetMousePosition();
    Rectangle list;
    char buf[300];
    int i, changed = 0, nerr = 0;
    ui_panel(r, TH.panel, TH.border);
    ui_text(FONT_TITLE, slash ? slash + 1 : v->path, x, y, TH.text);
    y += ui_size(FONT_TITLE) + 6;
    for (i = 0; v->m && i < plob_mat_diag_count(v->m); i++) nerr += plob_mat_diag(v->m, i)->severity == PLOB_ERROR;
    if (v->m && plob_mat_ok(v->m)) {
        plob_mat_info in = plob_mat_get_info(v->m);
        snprintf(buf, sizeof buf, "'%s'  tile %g x %g m  texel %g mm  %d nodes", in.name, in.tile[0], in.tile[1], in.texel * 1000,
                 plob_mat_node_count(v->m));
        ui_text_fit(FONT_SMALL, buf, x, y, r.width - 32, TH.dim);
    } else {
        snprintf(buf, sizeof buf, v->m ? "%d error%s" : "loading", nerr, nerr == 1 ? "" : "s");
        ui_text(FONT_SMALL, buf, x, y, v->m ? TH.error : TH.dim);
    }
    y += ui_size(FONT_SMALL) + 12;
    DrawRectangleRec((Rectangle){r.x, y - 4, r.width, 1}, TH.border);
    if (v->m && plob_mat_param_count(v->m)) {
        y += 6;
        draw_params(v, x, &y, r.width - 32);
        DrawRectangleRec((Rectangle){r.x, y - 4, r.width, 1}, TH.border);
    }
    list = (Rectangle){r.x + 1, y, r.width - 2, r.y + r.height - y - 1};
    ylist = y;

    /* the rows' heights (a selected record shows its fields) */
    for (i = 0; i < v->nrows; i++) total += lh + (i == v->sel && v->rows[i].kind == 3 ? chip_h() : 0);
    if (CheckCollisionPointRec(mp, list)) v->scroll -= GetMouseWheelMoveV().y * lh * 3;
    if (v->follow && v->sel >= 0) { /* keep the selection in view */
        float sy = 0;
        for (i = 0; i < v->sel; i++) sy += lh;
        if (sy - v->scroll < 0) v->scroll = sy - lh;
        if (sy + lh * 2 + chip_h() - v->scroll > list.height) v->scroll = sy + lh * 2 + chip_h() - list.height;
        v->follow = 0;
    }
    if (v->scroll > total - list.height + lh) v->scroll = total - list.height + lh;
    if (v->scroll < 0) v->scroll = 0;

    gut = ui_measure(FONT_MONO_SMALL, "000") + 14;
    BeginScissorMode((int)list.x, (int)list.y, (int)list.width, (int)list.height);
    top = ylist - v->scroll;
    for (i = 0; i < v->nrows; i++) {
        const crow *rw = &v->rows[i];
        float h = lh + (i == v->sel && rw->kind == 3 ? chip_h() : 0);
        Rectangle row = {list.x, top, list.width, lh};
        int hover = rw->kind && CheckCollisionPointRec(mp, row) && CheckCollisionPointRec(mp, list);
        if (top + h >= list.y && top <= list.y + list.height) {
            if (i == v->sel) DrawRectangleRec((Rectangle){list.x, top, list.width, h}, TH.accent_bg);
            else if (hover) DrawRectangleRec(row, TH.hover);
            if (rw->kind) DrawRectangleRec((Rectangle){list.x, top + 3, 3, lh - 6}, i == v->sel ? TH.accent : TH.faint);
            snprintf(buf, sizeof buf, "%d", i + 1);
            ui_text(FONT_MONO_SMALL, buf, x + gut - 10 - ui_measure(FONT_MONO_SMALL, buf), top + (lh - ui_size(FONT_MONO_SMALL)) / 2,
                    rw->sev == PLOB_ERROR ? TH.error : rw->sev == PLOB_WARNING ? TH.warning : TH.faint);
            draw_code(v->text + rw->start, rw->len, x + gut, top + (lh - ui_size(FONT_MONO)) / 2, list.width - gut - 24);
            if (i == v->sel && rw->kind == 3) { /* the generator's outputs */
                float cx = x + gut, cy = top + lh + 2;
                int k;
                for (k = 0; k < rw->nfields; k++) {
                    float cw = ui_measure(FONT_SMALL, rw->fields[k]) + 16;
                    Rectangle chip = {cx, cy, cw, chip_h() - 6};
                    int on = k == v->field, ch = CheckCollisionPointRec(mp, chip);
                    if (cx + cw > list.x + list.width - 8) break;
                    ui_panel(chip, on ? TH.accent : ch ? TH.hover : TH.panel_alt, on ? TH.accent : TH.border);
                    ui_text(FONT_SMALL, rw->fields[k], cx + 8, cy + (chip.height - ui_size(FONT_SMALL)) / 2, on ? TH.bg : TH.text);
                    if (ch && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && k != v->field) {
                        v->field = k;
                        changed = 1;
                    }
                    cx += cw + 6;
                }
            }
            if (hover && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && i != v->sel) {
                v->sel = i;
                v->field = 0;
                changed = 1;
            }
        }
        top += h;
    }
    EndScissorMode();
    return changed;
}

/* A lighting slider: label and value above a track. 1 while it changes the value. */
static int light_slider(mview *v, int id, Rectangle r, const char *label, const char *value, double *x, double lo, double hi) {
    Vector2 mp = GetMousePosition();
    float t = (float)((*x - lo) / (hi - lo)), ty = r.y + ui_size(FONT_SMALL) + 12;
    Rectangle hit = {r.x - 6, ty - 10, r.width + 12, 24};
    ui_text(FONT_SMALL, label, r.x, r.y, TH.dim);
    ui_text(FONT_SMALL, value, r.x + r.width - ui_measure(FONT_SMALL, value), r.y, TH.text);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    DrawRectangleRec((Rectangle){r.x, ty, r.width, 4}, TH.panel_alt);
    DrawRectangleRec((Rectangle){r.x, ty, r.width * t, 4}, TH.accent);
    DrawCircleV((Vector2){r.x + r.width * t, ty + 2}, 7, v->drag == id ? TH.accent : TH.text);
    if (!v->drag && IsMouseButtonPressed(MOUSE_BUTTON_LEFT) && CheckCollisionPointRec(mp, hit)) v->drag = id;
    if (v->drag == id) {
        double nv = lo + (hi - lo) * fmin(1, fmax(0, (mp.x - r.x) / r.width));
        if (nv != *x) {
            *x = nv;
            return 1;
        }
    }
    return 0;
}

static void reset_light(mat_light *l) {
    l->hour = 15.3; /* the afternoon sun of the fixed setup */
    l->overcast = 0;
    l->ev = 0;
    l->angle = 0;
}

/* The lighting strip above the sheet. 1 when a value changed. */
static int draw_lighting(mview *v, Rectangle r) {
    float w = (r.width - 40 - 3 * 24) / 4, x = r.x + 20, y = r.y + 10;
    char val[4][32];
    int hh = (int)v->light.hour, mm = (int)((v->light.hour - hh) * 60), changed = 0;
    snprintf(val[0], sizeof val[0], "%02d:%02d", hh, mm);
    snprintf(val[1], sizeof val[1], "%d%%", (int)(v->light.overcast * 100 + 0.5));
    snprintf(val[2], sizeof val[2], "%+.1f EV", v->light.ev);
    snprintf(val[3], sizeof val[3], "%d\xc2\xb0", (int)floor(v->light.angle + 0.5));
    DrawRectangleRec(r, TH.panel);
    DrawRectangleRec((Rectangle){r.x, r.y + r.height - 1, r.width, 1}, TH.border);
    changed |= light_slider(v, 1, (Rectangle){x, y, w, 0}, "Time of day", val[0], &v->light.hour, 5, 19);
    changed |= light_slider(v, 2, (Rectangle){x + (w + 24), y, w, 0}, "Overcast", val[1], &v->light.overcast, 0, 1);
    changed |= light_slider(v, 3, (Rectangle){x + 2 * (w + 24), y, w, 0}, "Exposure", val[2], &v->light.ev, -2, 2);
    changed |= light_slider(v, 4, (Rectangle){x + 3 * (w + 24), y, w, 0}, "Light angle (cube, raking)", val[3], &v->light.angle, -180, 180);
    return changed;
}

/* --light H,O,E,A (testing) */
static void parse_light(mat_light *l, const char *s) {
    if (s) sscanf(s, "%lf,%lf,%lf,%lf", &l->hour, &l->overcast, &l->ev, &l->angle);
}

/* --try NAME=V[,V,V];... (testing): values to try once the file is loaded */
static void apply_tries(mview *v, const char *spec) {
    const char *p = spec;
    while (p && *p) {
        char name[64];
        double val[3] = {0, 0, 0};
        int k, n = 0;
        const char *eq = strchr(p, '='), *end = strchr(p, ';');
        if (!eq || (end && end < eq)) break;
        snprintf(name, sizeof name, "%.*s", (int)(eq - p), p);
        p = eq + 1;
        while (n < 3) {
            char *e;
            val[n++] = strtod(p, &e);
            p = e;
            if (*p != ',') break;
            p++;
        }
        for (k = 0; v->m && k < plob_mat_param_count(v->m); k++) {
            plob_mat_param pp = plob_mat_param_get(v->m, k);
            if (!strcmp(pp.name, name) && pp.ncomp == n) set_try(v, &pp, val);
        }
        if (*p == ';') p++;
    }
}

int material_main(const char *path, const char *screenshot, int step, const char *keys, const char *light, const char *tries, int win_w,
                  int win_h, double wait) {
    mview v;
    double t_start, t_ready = 0;
    int exit_code = 0, frames_ready = 0, first = 1;
    memset(&v, 0, sizeof v);
    v.path = path;
    v.w.path = path;
    v.sel = -1;
    reset_light(&v.light);
    parse_light(&v.light, light);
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
    ui_init(GetWindowScaleDPI().x);
    t_start = GetTime();

    while (!WindowShouldClose()) {
        double now = GetTime();
        int sw = GetScreenWidth(), sh = GetScreenHeight(), gen, repost = 0;
        float pane_w = fminf(fmaxf(sw * 0.4f, 420), 760), strip_h = ui_size(FONT_SMALL) * 2 + 34;
        Rectangle pane = {0, 0, pane_w, (float)sh - 28}, strip = {pane_w, 0, sw - pane_w, strip_h},
                  view = {pane_w, strip_h, sw - pane_w, (float)sh - 28 - strip_h};
        if (file_poll(&v, now)) {
            if (first && step > 0) { /* --step N: the Nth node row */
                int i, k = 0;
                for (i = 0; i < v.nrows; i++)
                    if (v.rows[i].kind >= 2 && ++k == step) v.sel = i;
            }
            if (first && keys) {
                const char *c;
                for (c = keys; *c; c++) {
                    if (*c == 'j') step_sel(&v, 1);
                    if (*c == 'k') step_sel(&v, -1);
                    if (*c == 'l' && v.sel >= 0 && v.field + 1 < v.rows[v.sel].nfields) v.field++;
                    if (*c == 'h' && v.field > 0) v.field--;
                }
            }
            if (first) apply_tries(&v, tries);
            first = 0;
            v.follow = 1;
            repost = 1;
        }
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

        if (!screenshot && v.nrows) { /* keys */
            int old = v.sel, oldf = v.field;
            if (IsKeyPressed(KEY_J) || IsKeyPressed(KEY_DOWN)) step_sel(&v, 1);
            if (IsKeyPressed(KEY_K) || IsKeyPressed(KEY_UP)) step_sel(&v, -1);
            if ((IsKeyPressed(KEY_L) || IsKeyPressed(KEY_RIGHT)) && v.sel >= 0 && v.field + 1 < v.rows[v.sel].nfields) v.field++;
            if ((IsKeyPressed(KEY_H) || IsKeyPressed(KEY_LEFT)) && v.field > 0) v.field--;
            if (IsKeyPressed(KEY_R)) {
                reset_light(&v.light);
                repost = 1;
            }
            if (v.sel != old || v.field != oldf) repost = 1;
            if (IsKeyPressed(KEY_Q) && (IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_LEFT_CONTROL))) break;
        }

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
        if (draw_lighting(&v, strip)) post(&v, CAP_DRAG); /* quick while dragging */
        if (v.drag && !IsMouseButtonDown(MOUSE_BUTTON_LEFT)) { /* released: the full grid */
            v.drag = 0;
            repost = 1;
        }
        if (draw_pane(&v, pane)) repost = 1;
        if (v.tries_changed) { /* quick while a slider moves, else the full grid */
            v.tries_changed = 0;
            if (v.drag) post(&v, CAP_DRAG);
            else repost = 1;
        }
        if (repost && v.text) post(&v, CAP_FULL);
        { /* the status bar */
            char buf[400], node[160];
            int busy;
            pthread_mutex_lock(&v.w.mu);
            busy = v.w.busy || v.w.req_gen != v.w.res_gen;
            pthread_mutex_unlock(&v.w.mu);
            row_node(&v, node, sizeof node);
            DrawRectangle(0, sh - 28, sw, 28, TH.panel);
            DrawRectangle(0, sh - 28, sw, 1, TH.border);
            if (v.times[2] > 0)
                snprintf(buf, sizeof buf, "%s   evaluated %d x %d in %.2f s, drawn in %.2f s%s   j/k: the lines with nodes, h/l: a generator's outputs, "
                         "r: reset the lighting",
                         node[0] ? node : "the material", (int)v.times[2], (int)v.times[3], v.times[0], v.times[1], busy ? "   (updating)" : "");
            else snprintf(buf, sizeof buf, "%s", busy ? "evaluating..." : "");
            ui_text_fit(FONT_SMALL, buf, 12, (float)sh - 21, (float)sw - 24, TH.dim);
        }
        if (screenshot) {
            int ready;
            pthread_mutex_lock(&v.w.mu);
            ready = v.text && !v.w.busy && v.w.req_gen == v.w.res_gen && v.w.res_gen == v.shown_gen && v.shown_gen > 0;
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
    free(v.w.req.text);
    free(v.w.res_img.rgb);
    free(v.text);
    free(v.rows);
    plob_mat_free(v.m);
    if (v.tex.id) UnloadTexture(v.tex);
    ui_shutdown();
    CloseWindow();
    return exit_code;
}
