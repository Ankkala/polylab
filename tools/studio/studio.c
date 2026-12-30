/* Polylab Studio: a window onto a PLOB3D file. The steps on the left, the model as it is right
 * after the selected step in the middle, reloaded whenever the file changes on disk.
 *
 *     plob-studio FILE.plob
 *
 * A material file (.plobmat) opens the material view (material.c): its code, any node, and its contact
 * sheet under adjustable lighting, following the file; --step N shows the Nth node, --light
 * HOUR,OVERCAST,EV,ANGLE sets the lighting, --try NAME=V;... tries param values, --keys j/k/h/l move
 * the selection.
 *
 * Hidden options for testing: --screenshot OUT.png [--step N] [--size WxH] [--keys KEYS]
 * [--wait SECONDS] render one state, write it as a PNG and exit. KEYS are applied as if typed
 * (h help, x x-ray, w wireframe, e edges, t textures, o other objects, f frame, 1/3/7 views,
 * !/#/& their opposites, 5 ortho, j/k next/previous step, < > ^ v orbit, + - zoom). */
#include "studio.h"

#include "raymath.h"
#include "rlgl.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PLAY_INTERVAL 0.25

typedef struct options {
    const char *file;
    const char *screenshot;
    const char *keys;
    const char *light;  /* material view: H,O,E,A */
    const char *tries;  /* material view: NAME=V;... */
    int step;   /* -1: the default step */
    int w, h;
    double wait;
    double time; /* screenshots: the time animated materials show (default 0) */
} options;

static int parse_args(int argc, char **argv, options *o) {
    int i;
    memset(o, 0, sizeof *o);
    o->step = -1;
    o->w = 1360;
    o->h = 860;
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--screenshot") && i + 1 < argc) o->screenshot = argv[++i];
        else if (!strcmp(a, "--step") && i + 1 < argc) o->step = atoi(argv[++i]);
        else if (!strcmp(a, "--keys") && i + 1 < argc) o->keys = argv[++i];
        else if (!strcmp(a, "--light") && i + 1 < argc) o->light = argv[++i];
        else if (!strcmp(a, "--try") && i + 1 < argc) o->tries = argv[++i];
        else if (!strcmp(a, "--wait") && i + 1 < argc) o->wait = atof(argv[++i]);
        else if (!strcmp(a, "--time") && i + 1 < argc) o->time = atof(argv[++i]);
        else if (!strcmp(a, "--size") && i + 1 < argc) {
            if (sscanf(argv[++i], "%dx%d", &o->w, &o->h) != 2 || o->w < 200 || o->h < 150) return 0;
        } else if (!strcmp(a, "-h") || !strcmp(a, "--help")) return 0;
        else if (a[0] == '-' && a[1]) return 0;
        else if (!o->file) o->file = a;
        else return 0;
    }
    return o->file != NULL;
}

/* ------------------------------------------------------------------ state changes */

static int nsteps(const app *a) {
    const sdoc *d = model_doc(a->m);
    return d ? d->nsteps : 0;
}

static void go_to(app *a, int k) {
    int n = nsteps(a);
    if (!model_doc(a->m)) return;
    if (n == 0) {
        a->cur = 0;
        return;
    }
    if (k < 1) k = 1;
    if (k > n) k = n;
    a->cur = k;
    a->follow = 1;
}

static void frame(app *a, int selection) {
    const snapshot *s = a->shown;
    float aspect = a->r_view.height > 1 ? a->r_view.width / a->r_view.height : 1.5f;
    if (!s) return;
    if (selection && s->has_sel_bounds && s->sel_count > 0) { /* with room around it, never a pinpoint */
        float lo[3], hi[3], model_r = 0;
        int k;
        for (k = 0; k < 3; k++) {
            float m = (s->smin[k] + s->smax[k]) / 2, h = (s->smax[k] - s->smin[k]) / 2 * 1.3f;
            lo[k] = m - h;
            hi[k] = m + h;
            if (s->has_bounds) model_r += (s->bmax[k] - s->bmin[k]) * (s->bmax[k] - s->bmin[k]) / 4;
        }
        cam_frame(&a->cam, lo, hi, aspect, sqrtf(model_r) * 0.08f);
    } else if (s->has_solid_bounds && a->opt.others == OTHERS_SHOWN) { /* the whole model */
        float lo[3], hi[3];
        int k;
        for (k = 0; k < 3; k++) {
            lo[k] = s->has_bounds && s->bmin[k] < s->omin[k] ? s->bmin[k] : s->omin[k];
            hi[k] = s->has_bounds && s->bmax[k] > s->omax[k] ? s->bmax[k] : s->omax[k];
        }
        cam_frame(&a->cam, lo, hi, aspect, 0);
    } else if (s->has_bounds) {
        cam_frame(&a->cam, s->bmin, s->bmax, aspect, 0);
    } else if (s->has_ghost_bounds) { /* the current object is empty: the others */
        cam_frame(&a->cam, s->gmin, s->gmax, aspect, 0);
    }
}

static void on_loaded(app *a) {
    const sdoc *d = model_doc(a->m), *old = model_prev_doc(a->m);
    if (!old) {
        a->cur = doc_default_step(d);
        a->follow = 1;
        return;
    }
    /* following the end stays at the end; otherwise keep the step number */
    if (a->cur >= old->nsteps || a->cur == doc_default_step(old)) a->cur = doc_default_step(d);
    else if (a->cur > d->nsteps) a->cur = d->nsteps;
    if (a->cur < 1 && d->nsteps) a->cur = 1;
    a->follow = 1;
    if (d->nsteps != old->nsteps)
        snprintf(a->toast, sizeof a->toast, "Reloaded \xc2\xb7 %d steps (%+d)", d->nsteps, d->nsteps - old->nsteps);
    else
        snprintf(a->toast, sizeof a->toast, "Reloaded \xc2\xb7 %d steps", d->nsteps);
    a->toast_time = a->now;
}

/* Show the newest available state for the current step. Until it is ready the previous one stays
 * on screen, so scrubbing and reloading never flash an empty view. */
static void update_shown(app *a) {
    snapshot *s = model_get(a->m, a->cur);
    if (!s || s == a->shown) return;
    snapshot_retain(s);
    snapshot_release(a->shown);
    a->shown = s;
    gpu_scene_upload(&a->gpu, s);
    if (!a->framed && (s->has_bounds || s->has_ghost_bounds)) {
        frame(a, 0);
        a->framed = 1;
    }
}

static int is_ready(app *a) {
    const sdoc *d = model_doc(a->m);
    if (!d) return model_load_failed(a->m);
    return a->shown && a->shown->gen == d->gen && a->shown->step == doc_effective_step(d, a->cur) && !tex_busy();
}

/* ------------------------------------------------------------------ input */

static int ctrl_down(void) {
    return IsKeyDown(KEY_LEFT_CONTROL) || IsKeyDown(KEY_RIGHT_CONTROL) || IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER);
}

static int shift_down(void) { return IsKeyDown(KEY_LEFT_SHIFT) || IsKeyDown(KEY_RIGHT_SHIFT); }

static void toggle_play(app *a) {
    int n = nsteps(a);
    if (a->playing) {
        a->playing = 0;
        return;
    }
    if (n < 2) return;
    if (a->cur >= n) go_to(a, 1);
    a->playing = 1;
    a->play_last = a->now;
}

/* One command, from the keyboard or from --keys. */
static void command(app *a, int key, int ctrl, int shift) {
    int step_key = 1;
    switch (key) {
    case KEY_UP:
    case KEY_K: go_to(a, ctrl && key == KEY_UP ? 1 : a->cur - 1); break;
    case KEY_DOWN:
    case KEY_J: go_to(a, ctrl && key == KEY_DOWN ? nsteps(a) : a->cur + 1); break;
    case KEY_PAGE_UP: go_to(a, a->cur - 10); break;
    case KEY_PAGE_DOWN: go_to(a, a->cur + 10); break;
    case KEY_HOME:
        if (ctrl) {
            go_to(a, 1);
        } else {
            frame(a, 0);
            step_key = 0;
        }
        break;
    case KEY_END: go_to(a, nsteps(a)); break;
    default: step_key = 0; break;
    }
    if (step_key) {
        a->playing = 0;
        return;
    }
    switch (key) {
    case KEY_SPACE: toggle_play(a); break;
    case KEY_W: a->opt.wire = !a->opt.wire; break;
    case KEY_E: a->opt.edges = !a->opt.edges; break;
    case KEY_X: a->opt.xray = !a->opt.xray; break;
    case KEY_T: a->opt.textures = !a->opt.textures; break;
    case KEY_O: a->opt.others = (others_mode(&a->opt, a->shown) + 2) % 3; /* shown, ghosted, hidden */ break;
    case KEY_H: a->help = !a->help; break;
    case KEY_SLASH:
        if (shift) a->help = !a->help;
        break;
    case KEY_ESCAPE: a->help = 0; break;
    case KEY_F: frame(a, 1); break;
    case KEY_PERIOD:
    case KEY_KP_DECIMAL: frame(a, 0); break;
    case KEY_ONE:
    case KEY_KP_1: cam_axis_view(&a->cam, ctrl ? -1 : 1); break;
    case KEY_THREE:
    case KEY_KP_3: cam_axis_view(&a->cam, ctrl ? -3 : 3); break;
    case KEY_SEVEN:
    case KEY_KP_7: cam_axis_view(&a->cam, ctrl ? -7 : 7); break;
    case KEY_FIVE:
    case KEY_KP_5:
        a->cam.ortho = !a->cam.ortho;
        a->cam.auto_ortho = 0;
        break;
    default: break;
    }
}

/* Returns 1 to quit (Cmd+Q / Cmd+W). */
static int keyboard(app *a) {
    static const int keys[] = {KEY_UP, KEY_DOWN, KEY_K, KEY_J, KEY_PAGE_UP, KEY_PAGE_DOWN, KEY_HOME, KEY_END, KEY_SPACE,
                               KEY_W, KEY_E, KEY_X, KEY_T, KEY_O, KEY_H, KEY_SLASH, KEY_ESCAPE, KEY_F, KEY_PERIOD, KEY_KP_DECIMAL, KEY_ONE,
                               KEY_KP_1, KEY_THREE, KEY_KP_3, KEY_SEVEN, KEY_KP_7, KEY_FIVE, KEY_KP_5};
    int i, ctrl = ctrl_down(), shift = shift_down();
    if ((IsKeyDown(KEY_LEFT_SUPER) || IsKeyDown(KEY_RIGHT_SUPER)) && (IsKeyPressed(KEY_Q) || IsKeyPressed(KEY_W))) return 1;
    for (i = 0; i < (int)(sizeof keys / sizeof keys[0]); i++) {
        int k = keys[i];
        int repeat = k == KEY_UP || k == KEY_DOWN || k == KEY_K || k == KEY_J || k == KEY_PAGE_UP || k == KEY_PAGE_DOWN;
        if (IsKeyPressed(k) || (repeat && IsKeyPressedRepeat(k))) {
            command(a, k, ctrl, shift);
            a->last_input = a->now;
        }
    }
    return 0;
}

static void mouse(app *a, const vframe *f) {
    Vector2 m = GetMousePosition(), d = GetMouseDelta(), wheel = GetMouseWheelMoveV();
    int in_view = CheckCollisionPointRec(m, a->r_view);
    int on_divider = fabsf(m.x - a->pane_w) <= 4 && m.y < a->r_status.y;
    int any = IsMouseButtonDown(MOUSE_BUTTON_LEFT) || IsMouseButtonDown(MOUSE_BUTTON_RIGHT) || IsMouseButtonDown(MOUSE_BUTTON_MIDDLE);

    if (any || d.x != 0 || d.y != 0 || wheel.x != 0 || wheel.y != 0) a->last_input = a->now;
    if (a->drag != DRAG_NONE && !any) a->drag = DRAG_NONE;
    if (a->drag == DRAG_NONE) {
        if (IsMouseButtonPressed(MOUSE_BUTTON_LEFT)) {
            if (on_divider) a->drag = DRAG_DIVIDER;
            else if (in_view) a->drag = shift_down() ? DRAG_PAN : DRAG_ORBIT;
        } else if ((IsMouseButtonPressed(MOUSE_BUTTON_RIGHT) || IsMouseButtonPressed(MOUSE_BUTTON_MIDDLE)) && in_view) {
            a->drag = DRAG_PAN;
        }
    }
    SetMouseCursor(on_divider || a->drag == DRAG_DIVIDER ? MOUSE_CURSOR_RESIZE_EW : MOUSE_CURSOR_DEFAULT);
    switch (a->drag) {
    case DRAG_ORBIT: cam_orbit(&a->cam, d.x, d.y); break;
    case DRAG_PAN: cam_pan(&a->cam, f, d.x, d.y); break;
    case DRAG_DIVIDER: a->pane_w = m.x; break;
    default: break;
    }
    if (in_view && a->drag == DRAG_NONE && wheel.y != 0) cam_zoom(&a->cam, f, wheel.y, m);
}

/* --keys: characters to commands */
static void type_keys(app *a, const char *keys) {
    for (; keys && *keys; keys++) {
        vframe f = cam_resolve(&a->cam, a->r_view, a->shown);
        Vector2 mid = {a->r_view.x + a->r_view.width / 2, a->r_view.y + a->r_view.height / 2};
        switch (*keys) {
        case 'h': command(a, KEY_H, 0, 0); break;
        case 'x': command(a, KEY_X, 0, 0); break;
        case 'w': command(a, KEY_W, 0, 0); break;
        case 'e': command(a, KEY_E, 0, 0); break;
        case 't': command(a, KEY_T, 0, 0); break;
        case 'o': command(a, KEY_O, 0, 0); break;
        case 'f': command(a, KEY_F, 0, 0); break;
        case '.': command(a, KEY_PERIOD, 0, 0); break;
        case '1': command(a, KEY_ONE, 0, 0); break;
        case '3': command(a, KEY_THREE, 0, 0); break;
        case '7': command(a, KEY_SEVEN, 0, 0); break;
        case '!': command(a, KEY_ONE, 1, 0); break;
        case '#': command(a, KEY_THREE, 1, 0); break;
        case '&': command(a, KEY_SEVEN, 1, 0); break;
        case '5': command(a, KEY_FIVE, 0, 0); break;
        case 'j': command(a, KEY_J, 0, 0); break;
        case 'k': command(a, KEY_K, 0, 0); break;
        case '<': cam_orbit(&a->cam, 90, 0); break;
        case '>': cam_orbit(&a->cam, -90, 0); break;
        case '^': cam_orbit(&a->cam, 0, -60); break;
        case 'v': cam_orbit(&a->cam, 0, 60); break;
        case '+': cam_zoom(&a->cam, &f, 3, mid); break;
        case '-': cam_zoom(&a->cam, &f, -3, mid); break;
        default: break;
        }
    }
}

/* ------------------------------------------------------------------ the frame */

static void draw_frame(app *a, const vframe *f) {
    BeginDrawing();
    ClearBackground(TH.bg);
    DrawRectangleGradientV((int)a->r_view.x, (int)a->r_view.y, (int)ceilf(a->r_view.width), (int)ceilf(a->r_view.height), TH.view_top,
                           TH.view_bottom);
    view_draw(f, &a->cam, &a->gpu, a->shown, &a->opt);
    view_draw_labels(f, a->shown, &a->opt);
    view_draw_gizmo(f, &a->opt);
    ui_overlays(a, f);
    {
        int clicked = ui_steps(a);
        if (clicked) {
            a->cur = clicked;
            a->playing = 0;
        }
    }
    ui_info(a);
    ui_status(a);
    ui_help(a);
}

int main(int argc, char **argv) {
    options opt;
    app a;
    float dpi;
    int phase = 0, ready_frames = 0, exit_code = 0, was_idle = 0;
    double t_start, t_ready = 0;

    if (!parse_args(argc, argv, &opt)) {
        fprintf(stderr, "usage: plob-studio FILE.plob | FILE.plobmat\n");
        return 2;
    }
    {   /* a material file: the material view (material.c) */
        size_t n = strlen(opt.file);
        if (n > 8 && !strcmp(opt.file + n - 8, ".plobmat")) return material_main(opt.file, opt.screenshot, opt.step, opt.keys, opt.light, opt.tries, opt.w, opt.h, opt.wait);
    }
    if (!FileExists(opt.file)) fprintf(stderr, "plob-studio: %s does not exist (yet); waiting for it\n", opt.file);

    memset(&a, 0, sizeof a);
    a.pane_w = 400;
    a.toast_time = -100;
    a.opt.edges = 1;
    a.opt.textures = 1;
    a.opt.others = OTHERS_SHOWN;
    cam_reset(&a.cam);

    SetTraceLogLevel(LOG_WARNING);
    SetConfigFlags(FLAG_WINDOW_HIGHDPI | FLAG_WINDOW_RESIZABLE | FLAG_MSAA_4X_HINT | FLAG_VSYNC_HINT);
    {
        char title[512];
        const char *slash = strrchr(opt.file, '/');
        snprintf(title, sizeof title, "%s \xe2\x80\x94 Polylab Studio", slash ? slash + 1 : opt.file);
        InitWindow(opt.w, opt.h, title);
    }
    if (!IsWindowReady()) {
        fprintf(stderr, "plob-studio: cannot open a window (is a display available and awake?)\n");
        return 1;
    }
    SetWindowMinSize(720, 420);
    SetExitKey(KEY_NULL);
    SetTargetFPS(60);
    dpi = GetWindowScaleDPI().x;
    a.opt.dpi = dpi;
    ui_init(dpi);
    view_init();
    tex_init();
    a.m = model_open(opt.file);
    t_start = GetTime();

    while (!WindowShouldClose()) {
        int ev;
        vframe f;
        float ndpi = GetWindowScaleDPI().x;
        a.now = GetTime();
        a.opt.time = opt.screenshot ? opt.time : a.now - t_start; /* animated materials; screenshots show --time (0) */
        if (fabsf(ndpi - dpi) > 0.01f) { /* moved to a screen with another scale */
            dpi = ndpi;
            a.opt.dpi = dpi;
            ui_shutdown();
            ui_init(dpi);
        }

        ev = model_poll(a.m, a.now);
        if (tex_poll(a.now)) a.last_input = a.now; /* a texture appeared or changed: draw it promptly */
        if (ev & MODEL_EV_LOADED) {
            on_loaded(&a);
            if (opt.screenshot && phase == 0 && opt.step >= 0) go_to(&a, opt.step);
        }

        if (!opt.screenshot && keyboard(&a)) break;
        ui_layout(&a);
        update_shown(&a);
        f = cam_resolve(&a.cam, a.r_view, a.shown);
        if (!opt.screenshot) mouse(&a, &f);

        /* playing: one step per interval, but never ahead of the engine */
        if (a.playing) {
            int n = nsteps(&a);
            if (a.cur >= n) a.playing = 0;
            else if (a.now - a.play_last >= PLAY_INTERVAL && model_get(a.m, a.cur + 1)) {
                a.cur++;
                a.follow = 1;
                a.play_last = a.now;
                update_shown(&a);
            }
        }
        model_want(a.m, a.cur, a.playing);

        /* idle (no input, nothing moving or pending): draw less often; file changes and
         * finished steps still show within a fraction of a second */
        if (!opt.screenshot) {
            int idle = a.now - a.last_input > 1.5 && !a.playing && a.now > a.toast_time + 2.5 && is_ready(&a) && !a.drag &&
                       !(a.opt.textures && a.shown && a.shown->animated);
            if (idle != was_idle) SetTargetFPS(idle ? 15 : 60);
            was_idle = idle;
        }

        f = cam_resolve(&a.cam, a.r_view, a.shown);
        draw_frame(&a, &f);

        if (opt.screenshot) {
            int ready = is_ready(&a);
            if (phase == 0 && ready) {
                type_keys(&a, opt.keys);
                phase = 1;
                ready = 0;
            }
            if (phase == 1 && ready) {
                if (!t_ready) t_ready = a.now;
                if (a.now - t_ready >= opt.wait && ++ready_frames >= 3) {
                    Image img;
                    rlDrawRenderBatchActive();
                    img = LoadImageFromScreen();
                    if (!ExportImage(img, opt.screenshot)) exit_code = 1;
                    UnloadImage(img);
                    EndDrawing();
                    break;
                }
            }
            if (a.now - t_start > 60) {
                fprintf(stderr, "plob-studio: timed out waiting for the model\n");
                exit_code = 1;
                EndDrawing();
                break;
            }
        }
        EndDrawing();
    }

    gpu_scene_free(&a.gpu);
    snapshot_release(a.shown);
    model_close(a.m);
    view_shutdown();
    tex_shutdown();
    ui_shutdown();
    CloseWindow();
    return exit_code;
}
