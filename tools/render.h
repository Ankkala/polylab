/* render: software renderer for the agent tools (plob render). Not part of the PLOB3D library and
 * not part of the format: it draws what the engine built so an agent (or a person) can look at it.
 *
 * Input is a flat scene of triangles, lines and points in model space (meters, Z up). Output is an
 * RGB image laid out as a contact sheet of views. The renderer is deterministic (integer
 * rasterization after a double-precision projection, trig from dmath) so identical scenes give
 * identical PNG bytes, which keeps image-based tests stable.
 */
#ifndef PLOB_RENDER_H
#define PLOB_RENDER_H

#include <stddef.h>
#include <stdint.h>

typedef struct rn_image {
    int w, h;
    uint8_t *rgb; /* w*h*3, row-major, top row first */
} rn_image;

/* Triangle flags. */
enum {
    RN_SELECTED = 1,   /* drawn in the selection color, visible through other geometry (x-ray tint) */
    RN_ERROR = 2,      /* magenta: element named by a validation error */
    RN_WARNING = 4,    /* orange tint */
    RN_UNLIT = 8,      /* color used as is, no shading */
};

typedef struct rn_tri {
    double p[3][3];    /* counter-clockwise seen from the front */
    double n[3][3];    /* per-corner shading normal (unit); all three equal for flat shading */
    uint32_t color;    /* 0xRRGGBB base color */
    uint32_t flags;
    int32_t face;      /* source face index, or -1; edges of one face are not outlined inside it */
} rn_tri;

typedef struct rn_line {
    double a[3], b[3];
    uint32_t color;    /* 0xRRGGBB */
    uint32_t flags;    /* RN_SELECTED lines draw on top of everything, 2 px wide */
} rn_line;

typedef struct rn_point {
    double p[3];
    uint32_t color;
    uint32_t flags;    /* RN_SELECTED points draw on top as 5 px squares */
} rn_point;

typedef struct rn_label3d {   /* text anchored at a 3D point (markers, issue codes) */
    double p[3];
    uint32_t color;
    const char *text;
} rn_label3d;

typedef struct rn_scene {
    const rn_tri *tris; int ntris;
    const rn_line *lines; int nlines;     /* explicit lines: wire edges, selected edges, sharp edges */
    const rn_point *points; int npoints;
    const rn_label3d *labels; int nlabels;
    int draw_wire;                        /* outline every triangle edge that is a face boundary
                                             (edges shared by two tris of the same face are skipped) */
} rn_scene;

typedef enum rn_proj { RN_ORTHO, RN_PERSPECTIVE } rn_proj;

typedef struct rn_view {
    rn_proj proj;
    double dir[3];        /* direction the camera looks along (need not be unit) */
    double up[3];         /* approximate up vector */
    const char *label;    /* drawn in the cell's top-left corner, e.g. "front (-Y)" */
    int grid;             /* ortho only: draw a metric grid in the view plane with coordinate labels */
    /* Framing: if frame_radius > 0 the view centers on frame_center and fits a sphere of that
     * radius; otherwise it fits the scene's bounding box. */
    double frame_center[3];
    double frame_radius;
} rn_view;

typedef struct rn_sheet_opts {
    int cell_w, cell_h;   /* pixels per view */
    int cols;             /* views per row */
    const char *title;    /* optional line of text above the sheet */
    const char *footer;   /* optional line(s) of text below the sheet ('\n' separates lines) */
} rn_sheet_opts;

/* Render the views into one sheet. Returns 0 on success. img->rgb is malloc'd; free with rn_free. */
int rn_render_sheet(const rn_scene *scene, const rn_view *views, int nviews,
                    const rn_sheet_opts *opts, rn_image *img);
void rn_free(rn_image *img);

/* Standard six views: front (looking +Y), right (looking -X), top (looking -Z) as grid-labelled
 * orthographic views, then three perspective views from front-left-above, back-right-above and
 * below. Fills views[0..5]; returns 6. */
int rn_standard_views(rn_view *views);

/* Draw text into an image with the built-in bitmap font (ASCII 32..126), scale 1 = 6x10 px cells. */
void rn_text(rn_image *img, int x, int y, const char *text, uint32_t color, int scale);

/* PNG encoding (8-bit RGB, deflate-compressed, deterministic output). */
int rn_png_encode(const rn_image *img, uint8_t **out, size_t *out_len); /* *out malloc'd */
int rn_png_write(const char *path, const rn_image *img);

#endif
