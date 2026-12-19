/* plob render / plob watch: turn a result into a renderer scene and draw the contact sheet. */
#include "plob_tools.h"
#include "render.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#if defined(_WIN32)
#include <direct.h>
#include <windows.h>
#define mkdir_p(d) _mkdir(d)
#else
#include <time.h>
#include <unistd.h>
#define mkdir_p(d) mkdir(d, 0755)
#endif

typedef struct render_opts {
    const char *out;
    int at;
    int focus;
    int cell_w, cell_h;
} render_opts;

/* A soft, distinct color per material: by its index (0 is 'default', gray), so two materials
 * never share a color until the palette runs out. */
uint32_t material_color(int index) {
    static const uint32_t pal[] = {0xc9a27e, 0x8fa9c4, 0x9cbf8a, 0xd7c27a, 0xb79ac8, 0x86c1bd,
                                   0xd99a8e, 0xa7a28f, 0x7f97b8, 0xc4b5a0, 0x9fb7a3, 0xcfa6b9};
    if (index <= 0) return 0xb4b8bd;
    return pal[(index - 1) % (int)(sizeof pal / sizeof pal[0])];
}

static int is_state_error(const char *code) {
    static const char *const codes[] = {"degenerate", "zero-area", "non-manifold-edge", "flipped", "duplicate-face",
                                        "expect", "empty-selection", NULL};
    int i;
    for (i = 0; codes[i]; i++)
        if (!strcmp(codes[i], code)) return 1;
    return 0;
}

typedef struct scene_buf {
    rn_tri *tris;
    rn_line *lines;
    rn_point *points;
    rn_label3d *labels;
    int nl, capl, np, capp, nlab;
    char **labeltext;
} scene_buf;

static void add_line(scene_buf *s, const double *a, const double *b, uint32_t color, uint32_t flags) {
    if (s->nl == s->capl) {
        s->capl = s->capl ? s->capl * 2 : 256;
        s->lines = (rn_line *)realloc(s->lines, sizeof(rn_line) * (size_t)s->capl);
    }
    memcpy(s->lines[s->nl].a, a, sizeof(double) * 3);
    memcpy(s->lines[s->nl].b, b, sizeof(double) * 3);
    s->lines[s->nl].color = color;
    s->lines[s->nl].flags = flags;
    s->nl++;
}

static void add_point(scene_buf *s, const double *p, uint32_t color, uint32_t flags) {
    if (s->np == s->capp) {
        s->capp = s->capp ? s->capp * 2 : 256;
        s->points = (rn_point *)realloc(s->points, sizeof(rn_point) * (size_t)s->capp);
    }
    memcpy(s->points[s->np].p, p, sizeof(double) * 3);
    s->points[s->np].color = color;
    s->points[s->np].flags = flags;
    s->np++;
}

/* Build the scene. Elements of diagnostics are highlighted (errors magenta, warnings orange). */
static void build_scene(plob_result *r, rn_scene *sc, scene_buf *sb, double *sel_center, double *sel_radius) {
    plob_mesh m;
    plob_tris t;
    int i, k, nsel = 0;
    uint8_t *fflag;
    double lo[3] = {0, 0, 0}, hi[3] = {0, 0, 0};
    memset(sb, 0, sizeof *sb);
    plob_result_mesh(r, &m);
    plob_result_tris(r, &t);
    fflag = (uint8_t *)calloc((size_t)m.nfaces + 1, 1);
    for (i = 0; i < plob_result_diag_count(r); i++) {
        const plob_diag *d = plob_result_diag(r, i);
        uint32_t fl = d->severity == PLOB_ERROR ? RN_ERROR : d->severity == PLOB_WARNING ? RN_WARNING : 0;
        if (!fl || d->transient) continue;
        for (k = 0; k < d->nelems; k++) {
            if (d->kind == PLOB_FACE && d->elems[k] < m.nfaces) fflag[d->elems[k]] |= (uint8_t)fl;
            else if (d->kind == PLOB_EDGE && d->elems[2 * k] < m.nverts && d->elems[2 * k + 1] < m.nverts)
                add_line(sb, m.positions + 3 * d->elems[2 * k], m.positions + 3 * d->elems[2 * k + 1],
                         fl == RN_ERROR ? 0xff00ff : 0xff9900, RN_SELECTED);
            else if (d->kind == PLOB_VERT && d->elems[k] < m.nverts)
                add_point(sb, m.positions + 3 * d->elems[k], fl == RN_ERROR ? 0xff00ff : 0xff9900, RN_SELECTED);
        }
    }
    sb->tris = (rn_tri *)calloc((size_t)t.ntris + 1, sizeof(rn_tri));
    for (i = 0; i < t.ntris; i++) {
        rn_tri *tr = &sb->tris[i];
        int f = t.tri_face[i];
        for (k = 0; k < 3; k++) {
            int v = t.indices[3 * i + k];
            memcpy(tr->p[k], t.positions + 3 * v, sizeof(double) * 3);
            memcpy(tr->n[k], t.normals + 3 * v, sizeof(double) * 3);
        }
        {
            plob_material mt = plob_result_material(r, m.face_material[f]);
            tr->color = mt.defined ? ((uint32_t)(mt.color[0] * 255 + 0.5) << 16) | ((uint32_t)(mt.color[1] * 255 + 0.5) << 8) |
                                         (uint32_t)(mt.color[2] * 255 + 0.5)
                                   : material_color(m.face_material[f]);
        }
        tr->face = f;
        tr->flags = fflag[f];
        if (m.selection_kind == PLOB_FACE && m.face_selected[f]) tr->flags |= RN_SELECTED;
    }
    for (i = 0; i < m.nloose; i++)
        add_line(sb, m.positions + 3 * m.loose_edges[2 * i], m.positions + 3 * m.loose_edges[2 * i + 1], 0x303030, 0);
    /* selection: edges and vertices; also its bounds for --focus */
    for (i = 0; i < m.nverts; i++) {
        int on = 0;
        if (m.selection_kind == PLOB_VERT) on = m.vert_selected[i];
        if (on) add_point(sb, m.positions + 3 * i, 0xff3b1f, RN_SELECTED);
    }
    if (m.selection_kind == PLOB_EDGE)
        for (i = 0; i < m.nselected_edges; i++)
            add_line(sb, m.positions + 3 * m.selected_edges[2 * i], m.positions + 3 * m.selected_edges[2 * i + 1], 0xff7a00, RN_SELECTED);
    for (i = 0; i < m.nverts; i++) {
        int on = 0;
        if (m.selection_kind == PLOB_VERT) on = m.vert_selected[i];
        else if (m.selection_kind == PLOB_FACE) {
            /* vertices of selected faces */
        }
        if (!on) continue;
        for (k = 0; k < 3; k++) {
            double x = m.positions[3 * i + k];
            if (!nsel || x < lo[k]) lo[k] = x;
            if (!nsel || x > hi[k]) hi[k] = x;
        }
        nsel++;
    }
    if (m.selection_kind == PLOB_FACE)
        for (i = 0; i < m.nfaces; i++)
            if (m.face_selected[i])
                for (k = 0; k < m.face_size[i]; k++) {
                    int v = m.face_verts[m.face_start[i] + k], a;
                    for (a = 0; a < 3; a++) {
                        double x = m.positions[3 * v + a];
                        if (!nsel || x < lo[a]) lo[a] = x;
                        if (!nsel || x > hi[a]) hi[a] = x;
                    }
                    nsel++;
                }
    if (m.selection_kind == PLOB_EDGE)
        for (i = 0; i < 2 * m.nselected_edges; i++) {
            int v = m.selected_edges[i], a;
            for (a = 0; a < 3; a++) {
                double x = m.positions[3 * v + a];
                if (!nsel || x < lo[a]) lo[a] = x;
                if (!nsel || x > hi[a]) hi[a] = x;
            }
            nsel++;
        }
    *sel_radius = 0;
    if (nsel) {
        double d2 = 0;
        for (k = 0; k < 3; k++) {
            sel_center[k] = (lo[k] + hi[k]) / 2;
            d2 += (hi[k] - lo[k]) * (hi[k] - lo[k]);
        }
        *sel_radius = sqrt(d2) / 2 * 1.4 + 0.02;
    }
    /* markers */
    sb->nlab = plob_result_marker_count(r);
    sb->labels = (rn_label3d *)calloc((size_t)sb->nlab + 1, sizeof(rn_label3d));
    for (i = 0; i < sb->nlab; i++) {
        plob_marker mk = plob_result_marker(r, i);
        memcpy(sb->labels[i].p, mk.at, sizeof(double) * 3);
        sb->labels[i].color = 0x1060c0;
        sb->labels[i].text = mk.name;
        add_point(sb, mk.at, 0x1060c0, RN_SELECTED);
    }
    free(fflag);
    memset(sc, 0, sizeof *sc);
    sc->tris = sb->tris;
    sc->ntris = t.ntris;
    sc->lines = sb->lines;
    sc->nlines = sb->nl;
    sc->points = sb->points;
    sc->npoints = sb->np;
    sc->labels = sb->labels;
    sc->nlabels = sb->nlab;
    sc->draw_wire = 1;
}

static void free_scene(scene_buf *sb) {
    free(sb->tris);
    free(sb->lines);
    free(sb->points);
    free(sb->labels);
}

static const char *base_name(const char *path) {
    const char *s = strrchr(path, '/');
#if defined(_WIN32)
    const char *b = strrchr(path, '\\');
    if (b && (!s || b > s)) s = b;
#endif
    return s ? s + 1 : path;
}

static int render_file(const char *path, const render_opts *o) {
    plob_program *p = load_program(path);
    plob_result *r;
    rn_scene sc;
    scene_buf sb;
    rn_view views[6];
    rn_sheet_opts so;
    rn_image img;
    char out[1024], title[512], footer[4096];
    double sel_c[3] = {0, 0, 0}, sel_r = 0;
    int i, nviews, failed_step = 0, k, shown_state;
    size_t fl = 0;
    if (!p) return 1;
    r = plob_run(p, o->at);
    for (k = 0; k < plob_result_diag_count(r); k++) {
        const plob_diag *d = plob_result_diag(r, k);
        if (d->severity != PLOB_INFO && !d->transient) print_diag(stdout, path, d, p);
    }
    shown_state = plob_result_steps_run(r);
    if (!plob_result_ok(r) && plob_program_ok(p)) {
        /* the failing step: show its state if the mesh is consistent, else the state before it */
        const plob_diag *err = NULL;
        for (k = 0; k < plob_result_diag_count(r); k++)
            if (plob_result_diag(r, k)->severity == PLOB_ERROR) err = plob_result_diag(r, k);
        failed_step = plob_result_steps_run(r) + 1;
        if (err && is_state_error(err->code)) shown_state = failed_step;
        else {
            plob_result *prev = plob_run(p, plob_result_steps_run(r));
            /* keep the errors of the failing run for the footer, draw the previous state */
            plob_result *tmp = r;
            r = prev;
            prev = tmp;
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "showing the state before step %d, which failed:\n", failed_step);
            for (k = 0; k < plob_result_diag_count(prev); k++) {
                const plob_diag *d = plob_result_diag(prev, k);
                if (d->severity == PLOB_ERROR && fl < sizeof footer)
                    fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "error line %d: %s\n", d->line, d->message);
            }
            plob_result_free(prev);
        }
    }
    build_scene(r, &sc, &sb, sel_c, &sel_r);
    nviews = rn_standard_views(views);
    if (o->focus && sel_r > 0)
        for (i = 0; i < nviews; i++) {
            memcpy(views[i].frame_center, sel_c, sizeof sel_c);
            views[i].frame_radius = sel_r;
        }
    {
        int n = plob_program_step_count(p);
        int s = shown_state > n ? n : shown_state;
        plob_step_info si = plob_program_step(p, s);
        plob_mesh m;
        int sel = 0;
        plob_result_mesh(r, &m);
        if (m.selection_kind == PLOB_FACE)
            for (i = 0; i < m.nfaces; i++) sel += m.face_selected[i] != 0;
        else if (m.selection_kind == PLOB_VERT)
            for (i = 0; i < m.nverts; i++) sel += m.vert_selected[i] != 0;
        else sel = m.nselected_edges;
        snprintf(title, sizeof title, "%s   after step %d/%d%s%s (line %d)   %d verts  %d faces   selected: %d %s", base_name(path), s, n,
                 si.op ? ": " : "", si.op ? si.op : "", si.line, m.nverts, m.nfaces, sel,
                 m.selection_kind == PLOB_FACE ? "faces" : m.selection_kind == PLOB_EDGE ? "edges" : "verts");
        for (k = 0; k < plob_result_diag_count(r) && fl + 200 < sizeof footer; k++) {
            const plob_diag *d = plob_result_diag(r, k);
            if (d->severity == PLOB_INFO || d->transient) continue;
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl, "%s [%s] %s\n", plob_severity_name(d->severity), d->code, d->message);
        }
        if (fl + 160 < sizeof footer)
            fl += (size_t)snprintf(footer + fl, sizeof footer - fl,
                                   "red: selected faces (hatched where hidden)  orange: selected edges  blue tint: back faces%s",
                                   plob_result_marker_count(r) ? "  blue dots: markers" : "");
        if (fl && footer[fl - 1] == '\n') footer[--fl] = 0;
        if (!fl) footer[0] = 0;
    }
    memset(&so, 0, sizeof so);
    so.cell_w = o->cell_w;
    so.cell_h = o->cell_h;
    so.cols = 3;
    so.title = title;
    so.footer = footer[0] ? footer : NULL;
    if (rn_render_sheet(&sc, views, nviews, &so, &img) != 0) {
        fprintf(stderr, "plob: render failed\n");
        free_scene(&sb);
        plob_result_free(r);
        plob_program_free(p);
        return 1;
    }
    if (o->out) snprintf(out, sizeof out, "%s", o->out);
    else {
        const char *b = base_name(path);
        const char *dot = strrchr(b, '.');
        int len = dot ? (int)(dot - b) : (int)strlen(b);
        mkdir_p("out");
        if (o->at >= 0) snprintf(out, sizeof out, "out/%.*s.at%d.png", len, b, o->at);
        else snprintf(out, sizeof out, "out/%.*s.png", len, b);
    }
    if (rn_png_write(out, &img) != 0) {
        fprintf(stderr, "plob: can't write %s\n", out);
        k = 1;
    } else {
        printf("wrote %s\n", out);
        k = plob_result_ok(r) && !failed_step ? 0 : 1;
    }
    rn_free(&img);
    free_scene(&sb);
    plob_result_free(r);
    plob_program_free(p);
    return k;
}

static int parse_render_opts(int argc, char **argv, render_opts *o, const char **file) {
    int i;
    memset(o, 0, sizeof *o);
    o->at = PLOB_ALL_STEPS;
    o->cell_w = 480;
    o->cell_h = 400;
    *file = NULL;
    for (i = 0; i < argc; i++) {
        if (!strcmp(argv[i], "-o") && i + 1 < argc) o->out = argv[++i];
        else if (!strcmp(argv[i], "--at") && i + 1 < argc) o->at = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--focus")) o->focus = 1;
        else if (!strcmp(argv[i], "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &o->cell_w, &o->cell_h) != 2) return 0;
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "plob: unknown option %s\n", argv[i]);
            return 0;
        } else *file = argv[i];
    }
    return *file != NULL;
}

int cmd_render(int argc, char **argv) {
    render_opts o;
    const char *file;
    if (!parse_render_opts(argc, argv, &o, &file)) {
        fprintf(stderr, "usage: plob render FILE [-o OUT.png] [--at STEP] [--focus] [--size WxH]\n");
        return 2;
    }
    return render_file(file, &o);
}

static long long mtime_of(const char *path) {
    struct stat st;
    if (stat(path, &st) != 0) return -1;
#if defined(__APPLE__)
    return (long long)st.st_mtimespec.tv_sec * 1000000000LL + st.st_mtimespec.tv_nsec;
#else
    return (long long)st.st_mtime;
#endif
}

int cmd_watch(int argc, char **argv) {
    render_opts o;
    const char *file;
    long long last = -2;
    if (!parse_render_opts(argc, argv, &o, &file)) {
        fprintf(stderr, "usage: plob watch FILE [render options]\n");
        return 2;
    }
    for (;;) {
        long long t = mtime_of(file);
        if (t != last) {
            last = t;
            printf("---- %s\n", file);
            render_file(file, &o);
            fflush(stdout);
        }
#if defined(_WIN32)
        Sleep(200);
#else
        {
            struct timespec ts;
            ts.tv_sec = 0;
            ts.tv_nsec = 200000000L;
            nanosleep(&ts, NULL);
        }
#endif
    }
    return 0;
}
