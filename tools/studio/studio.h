/* Polylab Studio: a desktop viewer that shows a PLOB3D model step by step.
 *
 *   model.c   documents (file text, steps, diagnostics), snapshots (render-ready state after a
 *             step), the background worker that runs the engine, the snapshot cache, file watching
 *   texture.c the texture images models refer to: loaded off the main thread, uploaded, watched
 *   view.c    the 3D viewport: camera, shaders, GPU meshes, grid, gizmo, markers
 *   ui.c      fonts and the 2D interface: step list, info panel, status bar, overlays
 *   input.c   keys and clicks as events, so that none is missed or has a modifier that is up already;
 *             input_mac.m listens to them on a Mac
 *   studio.c  main: arguments, window, commands, the frame loop, screenshot mode
 *   material.c the material view: a .plobmat file's code, its nodes and contact sheet, params to try, lighting
 */
#ifndef PLOB_STUDIO_H
#define PLOB_STUDIO_H

#include "plob3d.h"
#include "raylib.h"

#include <stddef.h>
#include <stdint.h>

/* ------------------------------------------------------------------ model.c */

typedef struct sdiag {
    plob_severity severity;
    char *code;
    char *message;
    int line, col;
    int step;          /* 0 = loading or final checks */
    int transient;     /* warning resolved by a later step */
    int has_at;
    float at[3];       /* a representative position */
} sdiag;

typedef struct srow {
    int line, end_line; /* source lines of the step */
    char *op;
    char *args;         /* rest of the first line, trimmed, without a trailing comment */
    char *note;         /* trailing comment of the first line, or NULL */
    int severity;       /* worst diagnostic of the full run: -1 none, else plob_severity */
    int transient;      /* its warnings were all resolved by later steps */
    int comment_first;  /* the '#' block above that describes it (1-based lines), 0 if none */
    int comment_last;
} srow;

typedef struct sdoc {
    int gen;            /* unique per successful load */
    char *path;
    char *text;
    size_t len;
    int nlines;
    int *line_start;    /* nlines + 1 byte offsets */
    plob_program *prog; /* read by the worker only */
    int nsteps;
    srow *rows;         /* nsteps */
    int ndiags;
    sdiag *diags;       /* diagnostics of the full run, load-time warnings included */
    int last_ok;        /* steps completed by the full run */
    int fail_step;      /* step that stopped the run, 0 if none */
    int ok;             /* full run without errors, final checks included */
    double run_seconds; /* time of the full run */
    int users, doomed;  /* workers running it; free it when they are done (model.c, under its lock) */
} sdoc;

const char *doc_line(const sdoc *d, int line, int *len); /* 1-based; NULL if out of range */
int doc_default_step(const sdoc *d);                     /* last successful step (or 1) */
int doc_effective_step(const sdoc *d, int step);         /* the state shown for a step */

typedef struct smarker {
    char name[64];
    float at[3], dir[3];
} smarker;

/* A texture the drawn objects' faces use. File textures load from the path written in the model
 * (relative to it); a bake target from where `plob bake` writes it (out/bake/, tools/paths.c). */
enum { STEX_OPAQUE, STEX_CUTOUT, STEX_BLEND, STEX_ADD };

typedef struct sframe {  /* a frame of an animated material */
    double start;        /* seconds into the loop */
    double m[6];         /* UV transform: u' = m0 u + m1 v + m2, v' = m3 u + m4 v + m5 */
    int layer;           /* the UV layer it shows (0: default) */
    char *path;          /* the frame's texture, or NULL for the entry's */
    int baked, key;
} sframe;

typedef struct stex {
    char name[64];
    int alpha;           /* the material's alpha mode: STEX_* */
    char file[256];      /* as written in the model; "" for a bake target */
    char path[1024];     /* the image to load */
    int baked;           /* a bake target */
    int key;             /* transparent palette index, or -1 */
    int w, h;            /* declared size, 0 if not declared */
    int nfaces;          /* faces that show it (they have UVs) */
    int nfaces_nouv;     /* faces with its material but without UVs (drawn untextured) */
    int anim;            /* PLOB_ANIM_* (an animated material has an entry of its own) */
    double scroll[2];    /* PLOB_ANIM_SCROLL: UV units per second */
    int nframes;         /* PLOB_ANIM_FRAMES */
    sframe *frames;
    double period;       /* the frames' loop, seconds */
} stex;

/* A run of the triangle soup drawn with one texture: soup vertices first .. first + count - 1. */
typedef struct sgroup {
    int tex;             /* index into snapshot.texs, -1 for untextured faces */
    int first, count;
} sgroup;

/* Everything needed to draw the state after one step, built off the main thread. Floats are
 * world coordinates (meters, Z up). Segments are 6 floats (two points). */
typedef struct snapshot {
    int gen, step;              /* doc generation and the (effective) step it shows */
    int refs;                   /* main thread only */
    unsigned long long used;    /* LRU tick, main thread only */
    size_t bytes;
    int nverts, nfaces, ntris;
    plob_kind sel_kind;
    int sel_count;
    int has_bounds, has_sel_bounds;
    float bmin[3], bmax[3], smin[3], smax[3];
    int ntv;                    /* triangle soup: 3 * ntris vertices, grouped by texture */
    int notv;                   /* after them in the same arrays, the other objects' (see below) */
    float *tpos, *tnrm, *tsel;  /* tsel: 2 per vertex, x = 1 on selected faces */
    float *tuv;                 /* 2 per vertex: texture coordinates (u right, v down) */
    int nuvl; float **tuvl;     /* UV layers: tuvl[k] like tuv (k >= 1; a face without layer k has its default UVs) */
    unsigned char *tcol;        /* RGBA: the material color */
    int ngroups, nogroups; sgroup *groups; /* the current object's, then the others' */
    int ntex; stex *texs;
    int animated;               /* a texture entry is animated: keep drawing */
    /* objects: the current one is what the step worked on. The others are drawn as they are (the
     * soup's last notv vertices) or as ghosts; those that aren't exported, bake sources and helpers,
     * always as ghosts, and so is everything beside one of them. */
    int nobjects, cur_object;   /* cur_object -1: the current object is empty */
    char object_name[64];
    int nghost_tv; float *ghost_tpos, *ghost_tnrm;
    int nghost_edge; float *ghost_edge;
    int nsolid_tv, nsolid_edge; /* of those, the first ones belong to objects that can be drawn as they are */
    int has_ghost_bounds, has_solid_bounds;
    float gmin[3], gmax[3], omin[3], omax[3];
    int sym_axis;               /* mirror editing (`symmetry`) on: the plane axis = sym_at; -1 off */
    float sym_at;
    int nsel_tv;                /* selected faces only, for the x-ray pass */
    float *sel_tpos, *sel_tnrm;
    int nedge;  float *edge;    /* polygon edges */
    int nwire;  float *wire;    /* triangle diagonals (not polygon edges) */
    int nloose; float *loose;
    int nsel_edge; float *sel_edge;     /* selected edges */
    int nsel_fedge; float *sel_fedge;   /* edges of selected faces */
    int nsel_vert; float *sel_vert;     /* selected vertices, 3 floats each */
    int ndiag_edge; float *diag_edge;   /* elements flagged by this step's warnings */
    int ndiag_vert; float *diag_vert;
    int ndiag_face_tv; float *diag_tpos;
    int nmarkers; smarker *markers;
} snapshot;

void snapshot_retain(snapshot *s);
void snapshot_release(snapshot *s);

typedef struct model model;

enum { MODEL_EV_LOADED = 1, MODEL_EV_LOAD_FAILED = 2, MODEL_EV_SNAPSHOT = 4 };

model *model_open(const char *path);
void model_close(model *m);
int model_poll(model *m, double now);          /* watch the file, collect worker results: MODEL_EV_* */
const sdoc *model_doc(const model *m);         /* last good document, or NULL */
const sdoc *model_prev_doc(const model *m);    /* the one it replaced at the last MODEL_EV_LOADED */
int model_load_failed(const model *m);         /* the latest load attempt failed */
int model_load_error_count(const model *m);
const sdiag *model_load_error(const model *m, int i);
int model_ever_loaded(const model *m);
snapshot *model_get(model *m, int step);       /* cached state for a step (effective), or NULL */
void model_want(model *m, int step, int ahead); /* ask for a step, prefetch around it */
const char *model_path(const model *m);
const char *model_name(const model *m);        /* file name without directories */

/* ------------------------------------------------------------------ texture.c */

enum { TEX_LOADING, TEX_OK, TEX_MISSING, TEX_UNBAKED, TEX_BAD };

void tex_init(void);
void tex_shutdown(void);
/* Cache slot for an image (loaded on demand). cutout: for a cutout or blend material: transparent
 * texels take their neighbours' colour so it doesn't bleed into the edges when filtered. key >= 0:
 * that palette index is transparent (the texture's `key:`). */
int tex_acquire(const char *path, int baked, int cutout, int key);
int tex_poll(double now);                      /* watch files, upload loaded images; 1 if any changed */
int tex_busy(void);                            /* images being loaded for the view */
Texture2D tex_texture(int slot);               /* the image, or a checker while it can't be shown */
int tex_state(int slot);                       /* TEX_* */
int tex_size(int slot, int *w, int *h);        /* the loaded image's size; 0 if none */
const char *tex_error(int slot);               /* why it can't be read, or "" */

/* ------------------------------------------------------------------ view.c */

typedef struct vcam {
    Vector3 target;
    float yaw, pitch;    /* degrees; yaw 0 looks along -X, pitch 90 looks straight down */
    float dist;
    int ortho;
    int auto_ortho;      /* switched to ortho by an axis view; orbiting switches back */
    const char *name;    /* "Front", "Top"... or NULL for a free view */
} vcam;

enum { OTHERS_HIDDEN, OTHERS_GHOSTED, OTHERS_SHOWN };

typedef struct vopts {
    int edges, wire, xray;
    int textures;        /* T: draw textures (else the material colors) */
    double time;         /* seconds, for animated materials (0 in screenshots: what renders show) */
    int others;          /* O: the other objects: OTHERS_* */
    float dpi;
} vopts;

typedef struct gpu_scene {
    int valid;
    int gen, step;
    Mesh sel_surf, diag_surf;
    Mesh edge, wire, loose, sel_edge, sel_fedge, diag_edge;
    Mesh sel_vert, diag_vert;
    Mesh ghost, ghost_edge;   /* the others that can be drawn as they are, as ghosts */
    Mesh helper, helper_edge; /* the ones that are only ghosts */
    int has[14];
    int ngroups, nown;   /* the first nown are the current object's, the rest the others' */
    Mesh *group;         /* the surface, one mesh per texture group */
    int *group_tex;      /* texture cache slot per group, -1 untextured */
    int *group_alpha;    /* STEX_* per group */
    int **group_ftex;    /* an animated group's slot per frame (-1: the group's), else NULL */
    int *group_layer;    /* the UV layer in a group's texcoord buffer */
} gpu_scene;

typedef struct vframe {        /* the camera as resolved for one frame */
    Rectangle rect;
    Matrix view, proj;
    Vector3 eye, fwd, right, up;
    float half_h;              /* half view height at the target distance (world units) */
    float aspect;
    float znear, zfar;
} vframe;

int others_mode(const vopts *o, const snapshot *s); /* how the other objects are drawn now: OTHERS_* */
void view_init(void);
void view_shutdown(void);
void cam_reset(vcam *c);
void cam_frame(vcam *c, const float bmin[3], const float bmax[3], float aspect, float min_r);
void cam_axis_view(vcam *c, int which); /* 1 front, 3 right, 7 top; negative: the opposite side */
void cam_orbit(vcam *c, float dx, float dy);
void cam_pan(vcam *c, const vframe *f, float dx, float dy);
void cam_zoom(vcam *c, const vframe *f, float steps, Vector2 mouse);
vframe cam_resolve(const vcam *c, Rectangle rect, const snapshot *s);
Vector2 vframe_project(const vframe *f, Vector3 p, int *visible);

void gpu_scene_upload(gpu_scene *g, const snapshot *s);
void gpu_scene_free(gpu_scene *g);
void view_draw(const vframe *f, const vcam *c, const gpu_scene *g, const snapshot *s, const vopts *o);
void view_draw_labels(const vframe *f, const snapshot *s, const vopts *o);
void view_draw_gizmo(const vframe *f, const vopts *o);

/* ------------------------------------------------------------------ ui.c */

enum { FONT_UI, FONT_SMALL, FONT_TITLE, FONT_MONO, FONT_MONO_SMALL, FONT_COUNT };

typedef struct theme {
    Color bg, panel, panel_alt, border, text, dim, faint, accent, accent_bg, hover;
    Color error, error_bg, warning, warning_bg, comment, ok;
    Color op_add, op_select, op_attr, op_other;
    Color view_top, view_bottom;
    Color sel_face, sel_edge, sel_vert;
} theme;

extern theme TH;

void ui_init(float dpi);
void ui_shutdown(void);
float ui_size(int font);
float ui_text(int font, const char *s, float x, float y, Color c);              /* returns width */
float ui_text_n(int font, const char *s, int n, float x, float y, Color c);
float ui_measure(int font, const char *s);
float ui_measure_n(int font, const char *s, int n);
float ui_text_fit(int font, const char *s, float x, float y, float maxw, Color c); /* ellipsized */
int ui_wrap(int font, const char *s, float maxw, int *starts, int *lens, int max_lines);
float ui_snap(float v);        /* round to the physical pixel grid */
void ui_panel(Rectangle r, Color fill, Color border);

/* ------------------------------------------------------------------ material.c */

int material_main(const char *path, const char *screenshot, int step, const char *keys, const char *light, const char *tries, int w, int h,
                  double wait);

/* ------------------------------------------------------------------ the application (studio.c) */

/* ------------------------------------------------------------------ input.c */

typedef struct key_event {  /* input_mac.m has it too */
    int key;                /* raylib's KEY_* */
    int repeat;             /* held down */
    int shift, ctrl, super; /* down when it was pressed (super: Cmd) */
} key_event;

void input_init(void);          /* once the window is open */
void input_frame(void);         /* at the start of each frame */
int input_key(key_event *e);    /* the next key pressed since the last frame, until it returns 0 */
int input_clicked(void);        /* the left button went down since the last frame, if only for a moment */
int input_listen(void);         /* input_mac.m: have the window's events come to these two. 0: it can't */
void input_push(key_event e);
void input_press(void);

typedef struct app {
    model *m;
    int cur;                /* current step, 1..nsteps (0 when there are none) */
    snapshot *shown;        /* the snapshot on screen; a reference is held */
    gpu_scene gpu;
    vcam cam;
    vopts opt;
    int framed;             /* the camera was framed on the first model */
    int playing;
    double play_last;
    int help;
    double toast_time;
    char toast[160];
    float pane_w;
    float scroll;           /* step list scroll offset, pixels */
    int follow;             /* scroll the current step into view */
    int drag;               /* DRAG_* */
    float drag_y0, drag_scroll0;
    Rectangle r_pane, r_header, r_list, r_info, r_view, r_status;
    double now;
    double last_input;      /* for the idle frame rate */
} app;

enum { DRAG_NONE, DRAG_ORBIT, DRAG_PAN, DRAG_DIVIDER, DRAG_SCROLL, DRAG_LIST };

void ui_layout(app *a);
int ui_steps(app *a);                         /* header and step list; returns a clicked step or 0 */
void ui_info(app *a);                         /* details of the current step */
void ui_status(app *a);
void ui_overlays(app *a, const vframe *f);    /* HUD, banners, load errors, toast, busy */
void ui_help(app *a);

#endif
