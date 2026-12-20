/* render: software renderer for the agent tools (plob render). Not part of the PLOB3D library and
 * not part of the format: it draws what the engine built so an agent (or a person) can look at it.
 *
 * Input is a flat scene of triangles, lines and points in model space (meters, Z up), optionally
 * textured. Output is an RGB image laid out as a contact sheet of views. The renderer is
 * deterministic (integer rasterization after a double-precision projection using only + - * /
 * sqrt floor) so identical scenes give identical PNG bytes on every platform, which keeps
 * image-based tests stable.
 */
#ifndef PLOB_RENDER_H
#define PLOB_RENDER_H

#include <stddef.h>
#include <stdint.h>

typedef struct rn_image {
    int w, h;
    uint8_t *rgb; /* w*h*3, row-major, top row first */
} rn_image;

/* An RGBA8 image: textures, decoded PNGs, baked maps. */
typedef struct rn_rgba {
    int w, h;
    uint8_t *rgba; /* w*h*4, row-major, top row first */
} rn_rgba;

/* Triangle flags. */
enum {
    RN_SELECTED = 1,   /* drawn in the selection color, visible through other geometry (x-ray tint) */
    RN_ERROR = 2,      /* magenta: element named by a validation error */
    RN_WARNING = 4,    /* orange tint */
    RN_UNLIT = 8,      /* color used as is, no shading */
    RN_TEXTURED = 16,  /* base color from scene->textures[tex] at uv (texture times shading) */
    RN_CUTOUT = 32,    /* with RN_TEXTURED: texels with alpha below 0.5 are holes (alpha test) */
    RN_GLOW = 128,     /* with RN_TEXTURED: an additive material, drawn by its bright texels (dark ones are holes) */
    RN_OVERLAY = 64,   /* lines: on top of everything like selected ones, in their own color */
    RN_VCOLOR = 256,   /* vcolor multiplies each corner's color (corner colors, as shown: sRGB) */
};

typedef struct rn_tri {
    double p[3][3];    /* counter-clockwise seen from the front */
    double n[3][3];    /* per-corner shading normal (unit); all three equal for flat shading */
    uint32_t color;    /* 0xRRGGBB base color (untextured, or a texture that can't be drawn) */
    uint32_t flags;
    int32_t face;      /* source face index, or -1; edges of one face are not outlined inside it */
    int32_t tex;       /* RN_TEXTURED: index into rn_scene.textures */
    double uv[3][2];   /* RN_TEXTURED: per-corner texture coordinates, u right, v down, (0, 0) = the
                          image's top-left corner; outside 0..1 the texture repeats */
    uint32_t vcolor[3]; /* RN_VCOLOR: 0xRRGGBB per corner, multiplying its color */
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
    const rn_rgba *textures; int ntextures; /* sampled with wrap, perspective-correct, bilinear with
                                             mipmaps (nearest when a texel covers several pixels);
                                             alpha is only used by RN_CUTOUT triangles */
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

/* PNG encoding (8-bit RGB or RGBA, deflate-compressed, deterministic output). png.c */
int rn_png_encode(const rn_image *img, uint8_t **out, size_t *out_len); /* *out malloc'd */
int rn_png_write(const char *path, const rn_image *img);
int rn_png_encode_rgba(const rn_rgba *img, uint8_t **out, size_t *out_len);
int rn_png_write_rgba(const char *path, const rn_rgba *img);
/* Any of gray, gray + alpha, RGB, RGBA (channels 1..4), 8 or 16 bits per sample; 16-bit samples
 * are given big-endian, as PNG stores them. */
int rn_png_encode_px(const uint8_t *px, int w, int h, int channels, int bits, uint8_t **out, size_t *out_len);
int rn_png_write_px(const char *path, const uint8_t *px, int w, int h, int channels, int bits);

/* PNG decoding to RGBA8 (png_read.c, on the library's decoder): every PNG, any bit depth,
 * interlaced or not. Returns 0, or -1 with a one-line reason in err. out->rgba is malloc'd; free
 * with rn_rgba_free. key >= 0: that palette index is transparent (a texture's `key:`). */
int rn_png_decode(const uint8_t *data, size_t n, rn_rgba *out, char *err, size_t errlen);
int rn_png_load(const char *path, rn_rgba *out, char *err, size_t errlen);
int rn_png_decode_ex(const uint8_t *data, size_t n, int key, rn_rgba *out, char *err, size_t errlen);
int rn_png_load_ex(const char *path, int key, rn_rgba *out, char *err, size_t errlen);
void rn_rgba_free(rn_rgba *img);

#endif
