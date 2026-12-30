/* PLOB3D: Polylab object 3D. A 3D model format whose files are the modeling steps that make the
 * model, and the engine that runs them.
 *
 * Usage:
 *     plob_program *p = plob_load(text, len, "tank.plob");
 *     plob_result *r = plob_run(p, PLOB_ALL_STEPS);
 *     if (plob_result_ok(r)) { plob_tris t; plob_result_tris(r, &t); ... }
 *     for (int i = 0; i < plob_result_diag_count(r); i++) ... plob_result_diag(r, i) ...
 *     plob_result_free(r);
 *     plob_program_free(p);
 *
 * Coordinates are meters, right-handed, Z up; a model's front faces -Y. Faces wind
 * counter-clockwise seen from outside. Everything returned is owned by the result or program
 * and stays valid until it is freed.
 *
 * Threads: the library has no global mutable state. A program may be run by several threads at
 * once (plob_run only reads it). A result is not synchronized: plob_result_tris,
 * plob_result_corner_normals and plob_result_hash fill caches inside it, so one result belongs
 * to one thread at a time.
 *
 * Results are deterministic: the same file gives the same bits on every conforming platform.
 * plob_run refuses to run (error "fp-environment") if the floating-point environment or the
 * build would break that (fused multiply-add contraction, flush-to-zero, non-default rounding).
 */
#ifndef PLOB3D_H
#define PLOB3D_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef PLOB_API
#define PLOB_API
#endif

#define PLOB_LIBRARY_VERSION "0.1.0"
#define PLOB_ALL_STEPS (-1)

/* Format versions this engine implements, NULL-terminated. */
PLOB_API const char *const *plob_supported_versions(void);

typedef struct plob_program plob_program;
typedef struct plob_result plob_result;

typedef enum plob_severity { PLOB_INFO = 0, PLOB_WARNING = 1, PLOB_ERROR = 2 } plob_severity;
typedef enum plob_kind { PLOB_NONE = 0, PLOB_VERT = 1, PLOB_EDGE = 2, PLOB_FACE = 3 } plob_kind;

typedef struct plob_diag {
    plob_severity severity;
    const char *code;      /* stable identifier, e.g. "unknown-option", "non-manifold-edge" */
    const char *message;   /* one or more sentences for a person or an agent */
    int line, col;         /* 1-based source position; 0 when not tied to the source */
    int step;              /* 1-based step the diagnostic belongs to; 0 = loading */
    plob_kind kind;        /* kind of elements listed */
    int nelems;            /* elements involved (vertex/face indices; edges as vertex pairs) */
    const int *elems;      /* kind == PLOB_EDGE: 2 * nelems ints */
    int has_at;
    double at[3];          /* a representative position */
    int transient;         /* warnings: a later step resolved it. One that lasts to the end of the run lists
                            * its elements as they are then */
    int object;            /* the object the elements are of (its index), or -1 */
    const char *file;      /* id of the file it belongs to (the name given to plob_load for the root) */
} plob_diag;

/* ------------------------------------------------------------------ loading */

/* Parse and type-check a file. Always returns a program (NULL only if out of memory); check
 * plob_program_ok and the diagnostics. */
PLOB_API plob_program *plob_load(const char *source, size_t len, const char *filename);
PLOB_API void plob_program_free(plob_program *p);
PLOB_API int plob_program_ok(const plob_program *p);
PLOB_API const char *plob_program_version(const plob_program *p);
PLOB_API int plob_program_diag_count(const plob_program *p);
PLOB_API const plob_diag *plob_program_diag(const plob_program *p, int i);

typedef struct plob_step_info {
    int line, end_line;    /* source lines the step spans */
    const char *op;        /* operation name, e.g. "select.faces" */
} plob_step_info;
PLOB_API int plob_program_step_count(const plob_program *p);
PLOB_API plob_step_info plob_program_step(const plob_program *p, int step); /* 1-based */

/* References: the other files a file uses, known from its text (paths are string literals), in
 * text order. A host can fetch them, or declare them as dependencies, before running. */
typedef enum plob_ref_kind { PLOB_REF_IMAGE = 1, PLOB_REF_MATERIAL = 2, PLOB_REF_MODEL = 3 } plob_ref_kind;
typedef struct plob_reference {
    plob_ref_kind kind;
    const char *path;      /* as written: relative to the file, '/' separators */
    int line, step;
} plob_reference;
PLOB_API int plob_program_reference_count(const plob_program *p);
PLOB_API plob_reference plob_program_reference(const plob_program *p, int i);

/* ------------------------------------------------------------------ the host's files
 *
 * The library reads no files. A host that wants referenced files used (images for bakes, and
 * later materials and models) supplies a resolver (spec/files.md): resolve turns a path, as
 * written in the file with id `from`, into an id of the host's choosing that is equal for equal
 * files (an absolute path, a res:// path, an archive entry); fetch gives the bytes of an id. The
 * root file's id is the name given to plob_load. Ids never enter a hash. */
typedef struct plob_bytes {
    const uint8_t *data;
    size_t size;
} plob_bytes;
typedef struct plob_host {
    void *user;
    /* 0 on success; on failure a message in err */
    int (*resolve)(void *user, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen);
    int (*fetch)(void *user, const char *id, plob_bytes *out, char *err, size_t errlen);
    /* optional: called when the library is done with fetched bytes (it copies what it keeps) */
    void (*release)(void *user, const char *id, plob_bytes *bytes);
} plob_host;

/* ------------------------------------------------------------------ running */

/* Run steps 1..last (PLOB_ALL_STEPS for all). Final-state checks (expect, self-intersection)
 * run only when the whole program ran. Never NULL unless out of memory. */
PLOB_API plob_result *plob_run(const plob_program *p, int last);
/* plob_run with a host for referenced files. A model that defines materials from material files
 * needs one to run (the step reads the file); bakes and the build hash need one for any file.
 * The result keeps a copy of *host (its user pointer must stay valid while the result is used
 * for bakes or the build hash). host may be NULL. */
PLOB_API plob_result *plob_run_with(const plob_program *p, int last, const plob_host *host);
/* plob_run_with, sharing the models it references with other runs. Within a run each file that models
 * import or place runs once; a program that runs many models of a kind, as a game loading a folder of
 * them, runs it once for all with one plob_refs. For runs with the same host and files that don't
 * change meanwhile, one at a time; the results point into it: free them before it. */
typedef struct plob_refs plob_refs;
PLOB_API plob_refs *plob_refs_new(void);
PLOB_API plob_result *plob_run_refs(const plob_program *p, int last, const plob_host *host, plob_refs *refs);
PLOB_API void plob_refs_free(plob_refs *refs);
PLOB_API void plob_result_free(plob_result *r);
PLOB_API int plob_result_ok(const plob_result *r);           /* no errors */
PLOB_API int plob_result_steps_run(const plob_result *r);    /* steps completed */
PLOB_API int plob_result_diag_count(const plob_result *r);
PLOB_API const plob_diag *plob_result_diag(const plob_result *r, int i);

/* ------------------------------------------------------------------ the model
 *
 * A model is one or more named objects (meshes). Steps work on the current object; a file that
 * never says `object` has one object, "main". Objects left without vertices are omitted.
 * The single-object functions below (plob_result_mesh, plob_result_tris, ...) act on the
 * current object: the one the last step worked on. The plob_result_object_* forms take an
 * index 0 .. plob_result_object_count() - 1. */

enum { PLOB_OBJECT_MESH = 0, PLOB_OBJECT_INSTANCE = 1 };
typedef struct plob_object {
    const char *name;
    int exported;              /* 0 for bake sources and helpers (`object 'x', export: false`) */
    int kind;                  /* PLOB_OBJECT_MESH, or PLOB_OBJECT_INSTANCE: a placed model */
    double transform[12];      /* 3x4 row-major: p' = (t0 x + t1 y + t2 z + t3, t4 .. t7, t8 .. t11);
                                * identity for meshes, whose vertices are in world space */
    int mirrored;              /* the transform's determinant is negative: reverse the winding */
} plob_object;
PLOB_API int plob_result_object_count(const plob_result *r);
PLOB_API plob_object plob_result_object(const plob_result *r, int i);
PLOB_API int plob_result_current_object(const plob_result *r); /* index, or -1 if it is empty */
PLOB_API const char *plob_result_current_object_name(const plob_result *r); /* even when empty */
/* Mirror editing (`symmetry`) as the run left it: 1 when on, with the plane: axis (0 x, 1 y, 2 z)
 * = at; 0 when off (axis -1). An editing mode for tools to show, not part of the model. */
PLOB_API int plob_result_symmetry(const plob_result *r, int *axis, double *at);

/* An instance (spec/operations.md, `instance`): the model it places, and that model's result,
 * run once per file and params for the lifetime of r (owned by r; don't free it). A consumer
 * walks instances recursively, or takes everything as one soup with plob_result_flatten. */
typedef struct plob_instance {
    const char *path;          /* as written */
    const char *id;            /* the host's id */
    int nparams;               /* the params given, sorted by name */
    const char *const *param_names;
    const int *param_ncomp;    /* 1, or 3 for [x, y, z] */
    const double *param_values;/* 3 per param */
} plob_instance;
PLOB_API plob_instance plob_result_instance(const plob_result *r, int obj);
PLOB_API plob_result *plob_result_instance_result(const plob_result *r, int obj);


/* The polygon mesh as modeled. */
typedef struct plob_mesh {
    int nverts;
    const double *positions;   /* 3 * nverts */
    int nfaces;
    const int *face_start;     /* index into face_verts */
    const int *face_size;
    const int *face_verts;
    const int *face_material;  /* index into materials */
    const uint32_t *face_flags;/* PLOB_FACE_* */
    int nmaterials;
    const char *const *materials;
    int nloose;                /* loose edges (no faces), vertex pairs */
    const int *loose_edges;
    /* selection at the end of the run (useful for tools) */
    plob_kind selection_kind;
    const uint8_t *vert_selected;  /* nverts, when selection_kind == PLOB_VERT */
    const uint8_t *face_selected;  /* nfaces, when PLOB_FACE */
    int nselected_edges;           /* when PLOB_EDGE: vertex pairs */
    const int *selected_edges;
    const double *corner_uvs;      /* 2 per corner, aligned with face_verts; valid for faces with PLOB_FACE_HAS_UV */
    const double *corner_colors;   /* 4 per corner (linear RGBA); valid for faces with PLOB_FACE_HAS_COLOR (others are white) */
    int nuv_layers;                /* UV layers: 1 + those made with uv.layer */
    const char *const *uv_layer_names;   /* [0] is "default" (corner_uvs) */
    double *const *corner_uv_layers;     /* [k], k >= 1: 2 per corner, valid where face_uv_layers has bit k; [0] unused */
    const uint32_t *face_uv_layers;      /* per face: bit k when it has UVs in layer k (k >= 1) */
} plob_mesh;

/* PLOB_FACE_FAN: the face's triangles are the fan from its first corner (`fan`, `uv.set fan: true`),
 * for consumers that keep polygons and cut them so themselves */
enum { PLOB_FACE_SMOOTH = 1, PLOB_FACE_HAS_UV = 2, PLOB_FACE_HAS_COLOR = 8, PLOB_FACE_FAN = 16 };

PLOB_API void plob_result_mesh(const plob_result *r, plob_mesh *out);
PLOB_API void plob_result_object_mesh(const plob_result *r, int obj, plob_mesh *out);

/* Textures: images the file refers to (by path, never opened by the library) or that a bake in
 * the file produces. UVs are normalized texture coordinates: u to the right, v DOWN, (0, 0) at
 * the image's top-left corner, so pixel x = u * width; outside 0..1 the texture repeats. */
typedef struct plob_texture {
    const char *name;
    const char *file;          /* path as written in the model (relative to it), NULL if baked */
    int width, height;         /* declared size in pixels (0 when not declared) */
    double tile[2];            /* meters per repeat used by world-space UV projections */
    int baked;                 /* produced by a bake step of this file */
    const char *space;         /* "srgb" (default) or "linear": what the file's samples mean */
    int key;                   /* palette index that is transparent, or -1 */
    const char *origin;        /* imported: the id of the model that declared it (file is relative to
                                * it, and a bake target was baked there); NULL for this file */
    const char *origin_name;   /* imported: its name in that model (before a prefix) */
} plob_texture;
PLOB_API int plob_result_texture_count(const plob_result *r);
PLOB_API plob_texture plob_result_texture(const plob_result *r, int i);

/* A frame of a material's UV animation (material.animate): a UV transform and a texture. */
typedef struct plob_uv_frame {
    double duration;           /* seconds */
    double matrix[6];          /* UV units: u' = m0 u + m1 v + m2, v' = m3 u + m4 v + m5 */
    int texture_index;         /* this frame's texture, or -1 for the material's */
    int uv_layer;              /* the UV layer this frame shows (0, 'default', unless `uv:` names one) */
} plob_uv_frame;
enum { PLOB_ANIM_NONE = 0, PLOB_ANIM_SCROLL = 1, PLOB_ANIM_FRAMES = 2 };

/* Material properties (material.define); undefined materials get the defaults shown. */
typedef struct plob_material {
    const char *name;
    int defined;
    double color[3];           /* base color, linear 0..1 (default 0.8 gray; white with a texture, which it multiplies) */
    double metallic;           /* default 0 */
    double roughness;          /* default 0.8 */
    double emit[3];            /* emission color, default black */
    const char *texture;       /* texture name, or NULL */
    int texture_index;         /* index for plob_result_texture, or -1 */
    const char *alpha;         /* "opaque" (default), "cutout" (alpha-tested), "blend", "add" (additive: glows) */
    const char *file;          /* a material file (spec/materials.md) as written, or NULL. Its channels
                                * are the material; the fields above keep their defaults, for
                                * consumers that don't evaluate material files
                                * (plob_result_material_file gives it) */
    double tile[2];            /* the material file's tile in meters (0 without a file) */
    const char *origin;        /* imported: the id of the model that defined it (file is relative to it) */
    const char *origin_name;   /* imported: its name in that model (before a prefix) */
    /* UV animation (material.animate): at time t (seconds, looping), the faces' UVs go through a
     * transform. SCROLL: u' = u + scroll[0] * t, v' = v + scroll[1] * t. FRAMES: the frame whose
     * span holds t modulo the sum of the durations, with its matrix and texture. Renders and bakes
     * show time 0 (frame 0). */
    int animation;             /* PLOB_ANIM_* */
    double scroll[2];          /* UV units per second */
    int nframes;
    const plob_uv_frame *frames;
} plob_material;
PLOB_API int plob_result_material_count(const plob_result *r);
PLOB_API plob_material plob_result_material(const plob_result *r, int i); /* i < plob_result_material_count */

/* Shading normals per face corner (3 doubles per corner, aligned with face_verts). */
PLOB_API const double *plob_result_corner_normals(plob_result *r);
PLOB_API const double *plob_result_object_corner_normals(plob_result *r, int obj);

/* Tags: named face sets (parts). */
PLOB_API int plob_result_tag_count(const plob_result *r);
PLOB_API const char *plob_result_tag_name(const plob_result *r, int tag);
PLOB_API int plob_result_face_has_tag(const plob_result *r, int face, int tag);
PLOB_API int plob_result_object_face_has_tag(const plob_result *r, int obj, int face, int tag);

/* Edge attributes of the edge between vertices a and b. */
enum { PLOB_EDGE_SHARP = 1, PLOB_EDGE_SEAM = 2, PLOB_EDGE_CREASE = 4 };
PLOB_API uint32_t plob_result_edge_flags(const plob_result *r, int a, int b);
PLOB_API uint32_t plob_result_object_edge_flags(const plob_result *r, int obj, int a, int b);

/* A property's value: a tree, as JSON's. */
enum { PLOB_VALUE_NUMBER = 1, PLOB_VALUE_BOOL = 2, PLOB_VALUE_STRING = 3, PLOB_VALUE_LIST = 4, PLOB_VALUE_RECORD = 5 };
typedef struct plob_value {
    int kind;                  /* PLOB_VALUE_* */
    double number;             /* NUMBER; a BOOL's 0 or 1 */
    const char *string;        /* STRING, else NULL */
    int count;                 /* LIST, RECORD: how many items */
    const struct plob_value *items;
    const char *const *keys;   /* RECORD: the items' names, in strcmp order; else NULL */
} plob_value;
/* A record's value of that name, or NULL (also when record is NULL or no record). */
PLOB_API const plob_value *plob_value_get(const plob_value *record, const char *key);

/* Markers: named points (attachment points, pivots). */
typedef struct plob_marker {
    const char *name;
    int object;                /* the object it belongs to (index), or -1 if that object is empty */
    double at[3];
    double dir[3];             /* unit, or zero when not given */
    const plob_value *props;   /* its properties (`props:`), a RECORD, or NULL */
} plob_marker;
PLOB_API int plob_result_marker_count(const plob_result *r);
PLOB_API plob_marker plob_result_marker(const plob_result *r, int i);

/* Render-ready triangles: vertices split where normals or UVs differ (sharp edges, flat faces,
 * seams), triangles grouped by nothing in particular but listed in face order. Normals follow
 * the spec's shading rules (smooth/flat faces, sharp edges, weighted normals). */
typedef struct plob_tris {
    int nverts;
    const double *positions;   /* 3 * nverts */
    const double *normals;     /* 3 * nverts, unit */
    const double *uvs;         /* 2 * nverts (zero where a face has no UVs) */
    const double *colors;      /* 4 * nverts: linear RGBA corner colors (white where a face has none) */
    int has_colors;            /* some face has PLOB_FACE_HAS_COLOR */
    int nuv_layers;            /* as plob_mesh's (1 in plob_flat: the default layer only) */
    const double *const *layer_uvs; /* [k]: 2 * nverts, layer k's UVs (zero where a face has none); [0] is uvs */
    const int *source_vert;    /* nverts: index into plob_mesh vertices */
    int ntris;
    const int *indices;        /* 3 * ntris, counter-clockwise from outside */
    const int *tri_face;       /* ntris: source face */
    const double *tangents;    /* 4 * nverts: a unit tangent along +u, perpendicular to the normal,
                                * and w = 1 or -1: the bitangent, up the image (-v), is
                                * w * cross(normal, tangent). As glTF's TANGENT (spec/output.md) */
} plob_tris;
PLOB_API void plob_result_tris(plob_result *r, plob_tris *out);
PLOB_API void plob_result_object_tris(plob_result *r, int obj, plob_tris *out);

/* Every exported object as one triangle soup, instances placed (recursively): normals by the
 * inverse transpose, tangents by the transform, and the winding reversed where a transform
 * mirrors. Materials are merged by name. Cached in r. */
typedef struct plob_flat {
    plob_tris tris;            /* source_vert and tri_face are -1 */
    const int *tri_material;   /* per triangle: index into materials */
    const int *tri_object;     /* per triangle: the object of r it comes from (an instance's index for its geometry) */
    int nmaterials;
    const char *const *materials;
} plob_flat;
PLOB_API void plob_result_flatten(plob_result *r, plob_flat *out);

/* ------------------------------------------------------------------ baking
 *
 * A `bake` step renders a source object (typically a high-poly detail model) onto the UV
 * layout of selected faces of a target object into a texture of the model. plob_run only
 * records the bake; computing its pixels is a separate, deterministic call. The library reads
 * no files: when a source material uses a file texture, the baker fetches its bytes through the
 * host given to plob_run_with and decodes them itself. */

typedef struct plob_bake_info {
    int texture;               /* target texture index (plob_result_texture) */
    int width, height;         /* output size in pixels */
    const char *map;           /* "lit", "albedo", "ao" or "normal" */
    const char *source;        /* object sampled */
    const char *target;        /* object whose faces own the texels */
    int step;                  /* the step that declared it */
} plob_bake_info;
PLOB_API int plob_result_bake_count(const plob_result *r);
PLOB_API plob_bake_info plob_result_bake(const plob_result *r, int i);

typedef struct plob_baker plob_baker;
/* Prepare bake `i`; NULL on failure with a message in err. File textures the bake reads are
 * fetched through the result's host; without a host they aren't applied (such materials bake
 * with their color alone), and a host that fails to provide one makes the bake fail. */
PLOB_API plob_baker *plob_bake_begin(plob_result *r, int i, char *err, size_t errlen);
/* Compute rows y0 .. y1-1. Calls for disjoint row ranges may run on different threads at once;
 * the result doesn't depend on how rows are split. */
PLOB_API void plob_bake_rows(plob_baker *b, int y0, int y1);
/* Finish (edge padding), write width*height*4 bytes of RGBA8 to out, and free the baker. */
PLOB_API void plob_bake_end(plob_baker *b, uint8_t *rgba_out);
/* All of the above on one thread. Returns 0 on success. */
PLOB_API int plob_bake(plob_result *r, int i, uint8_t *rgba_out, char *err, size_t errlen);

/* 64-bit hash of the canonical serialization of the result (spec/output.md). Two engines agree
 * on a file exactly when they agree on this hash. Returned as 16 lowercase hex digits. */
PLOB_API const char *plob_result_hash(plob_result *r);

/* The build hash (spec/output.md): the result hash combined with the content of every file the
 * result uses, so it changes when any of them does: the cache key for anything built from the
 * model. Fetches every reference through the host; NULL on failure, with a message in err. */
PLOB_API const char *plob_result_build_hash(plob_result *r, char *err, size_t errlen);
/* The files the build hash read (after plob_result_build_hash): the file's references in text
 * order, each followed by the files it uses in turn (a material's images). */
typedef struct plob_dependency {
    const char *id;            /* the host's id */
    const char *path;          /* as written */
    const char *hash;          /* its content hash (spec/files.md), 16 hex digits */
    const char *from;          /* the id of the file that names it */
    plob_ref_kind kind;
} plob_dependency;
PLOB_API int plob_result_dependency_count(const plob_result *r);
PLOB_API plob_dependency plob_result_dependency(const plob_result *r, int i);

/* ------------------------------------------------------------------ materials
 *
 * A material file (`plobmat 0.1`, spec/materials.md) is a graph of image operations over one tile
 * of a tiling PBR material. Loading checks it and builds the graph; evaluating it at a resolution
 * gives the channel images, deterministically. Evaluation is staged so the host can spread rows
 * over its threads, as with bakes. */

typedef struct plob_mat plob_mat;
/* Material i's material file, loaded with the parameters the model gave (spec/operations.md,
 * material.define from:), or NULL. Owned by the result: evaluate it with plob_mat_begin. */
PLOB_API const plob_mat *plob_result_material_file(const plob_result *r, int i);
typedef struct plob_mat_eval plob_mat_eval;

PLOB_API plob_mat *plob_mat_load(const char *source, size_t len, const char *filename);
PLOB_API void plob_mat_free(plob_mat *m);
PLOB_API int plob_mat_ok(const plob_mat *m);
PLOB_API int plob_mat_diag_count(const plob_mat *m);
PLOB_API const plob_diag *plob_mat_diag(const plob_mat *m, int i);
PLOB_API const char *const *plob_mat_supported_versions(void);

typedef struct plob_mat_info {
    const char *name;
    double tile[2];            /* meters: the tile is tile[0] wide (x, u) and tile[1] high (y, v) */
    double texel;              /* reference texel size, meters */
    int ref_width, ref_height; /* the reference grid: round(tile / texel) */
    double height[2];          /* the height range the height channel is written over, meters */
} plob_mat_info;
PLOB_API plob_mat_info plob_mat_get_info(const plob_mat *m);

/* Parameters (`param`): numbers, switches (0/1) and colors. Setting one rebuilds the graph. */
typedef struct plob_mat_param {
    const char *name;
    int ncomp;                 /* 1, or 3 for a color */
    int is_switch;             /* true/false */
    double value[3];
    int has_range;
    double range[2];
    int overridden;            /* set by plob_mat_set_param, not the file's value */
} plob_mat_param;
PLOB_API int plob_mat_param_count(const plob_mat *m);
PLOB_API plob_mat_param plob_mat_param_get(const plob_mat *m, int i);
PLOB_API int plob_mat_set_param(plob_mat *m, const char *name, const double *values, int n, char *err, size_t errlen);

/* Image files the material uses (spec/files.md), in text order. */
PLOB_API int plob_mat_reference_count(const plob_mat *m);
PLOB_API plob_reference plob_mat_reference(const plob_mat *m, int i);

typedef enum plob_channel {
    PLOB_CH_BASECOLOR, PLOB_CH_NORMAL, PLOB_CH_HEIGHT, PLOB_CH_ROUGHNESS, PLOB_CH_METALLIC, PLOB_CH_AO,
    PLOB_CH_EMISSION, PLOB_CH_OPACITY, PLOB_CH_CLEARCOAT, PLOB_CH_CLEARCOAT_ROUGHNESS, PLOB_CH_ANISOTROPY,
    PLOB_CH_ANISOTROPY_DIRECTION, PLOB_CH_COUNT,
    PLOB_CH_NODE = PLOB_CH_COUNT       /* plob_mat_begin_node: the named node */
} plob_channel;
PLOB_API const char *plob_channel_name(int ch);        /* "baseColor", ... */
PLOB_API int plob_channel_components(int ch);          /* 3, 3, 1, ... */
PLOB_API int plob_mat_channel_given(const plob_mat *m, int ch); /* output explicitly (else its default) */

/* Names of the material's `let`s that are fields, and of the fields in records (`b.height` for
 * `let b = pattern.bricks(...)`), in text order, for previews of any node. */
PLOB_API int plob_mat_node_count(const plob_mat *m);
PLOB_API const char *plob_mat_node_name(const plob_mat *m, int i);

/* Evaluate on a w x h grid the channels in `channels` (bit 1 << PLOB_CH_*). A host is needed only
 * for materials that use image files. NULL on failure, with a message. */
PLOB_API plob_mat_eval *plob_mat_begin(const plob_mat *m, int w, int h, uint32_t channels, const plob_host *host, char *err,
                                       size_t errlen);
/* Evaluate the field of one `let` instead (read it as PLOB_CH_NODE). */
PLOB_API plob_mat_eval *plob_mat_begin_node(const plob_mat *m, const char *let_name, int w, int h, const plob_host *host,
                                            char *err, size_t errlen);
/* Stages run in order. For each: plob_mat_stage_begin once (any thread, but not concurrently with
 * anything else), then plob_mat_rows for disjoint row ranges, from any number of threads at
 * once, covering 0 .. h-1. A stage that isn't parallel must get all its rows in one call. */
PLOB_API int plob_mat_stage_count(const plob_mat_eval *e);
PLOB_API int plob_mat_stage_parallel(const plob_mat_eval *e, int stage);
PLOB_API void plob_mat_stage_begin(plob_mat_eval *e, int stage);
PLOB_API void plob_mat_rows(plob_mat_eval *e, int stage, int y0, int y1);
/* Everything on the calling thread. */
PLOB_API void plob_mat_run(plob_mat_eval *e);
/* After the last stage: the binary32 values of a channel (or the node), components interleaved,
 * rows top to bottom; NULL if it wasn't asked for. */
PLOB_API const float *plob_mat_channel(const plob_mat_eval *e, int ch, int *ncomp);
/* The channel written as the spec says (spec/materials.md, Outputs): bits 8 or 16, components
 * interleaved (out holds w * h * components values of uint8_t or uint16_t). */
PLOB_API void plob_mat_encode(const plob_mat_eval *e, int ch, int bits, void *out);
PLOB_API size_t plob_mat_peak_bytes(const plob_mat_eval *e); /* the most memory held at once */
PLOB_API void plob_mat_end(plob_mat_eval *e);

/* ------------------------------------------------------------------ images
 *
 * The library's PNG decoder (spec/files.md), used for referenced images and available to hosts:
 * any color type and bit depth, interlaced or not, to RGBA16 (8-bit samples are scaled by 257),
 * rows top to bottom. key >= 0 makes that palette index transparent. Gamma and color-profile
 * chunks are ignored. Returns 0 on success; free *rgba with plob_free. */
PLOB_API int plob_png_decode(const uint8_t *data, size_t size, int key, int *width, int *height, uint16_t **rgba,
                             char *err, size_t errlen);
PLOB_API void plob_free(void *p);

/* The state of the engine (cursor) for tools. */
PLOB_API void plob_result_cursor(const plob_result *r, double out[3]);

/* ------------------------------------------------------------------ the vocabulary */

/* The operations this engine knows, for tools and documentation. */
typedef struct plob_param_info {
    const char *name;
    const char *type;          /* e.g. "number", "[x, y, z]", "'region' | 'normals' | 'individual'" */
    int positional;            /* may be given without its name, in order */
    int required;
} plob_param_info;

typedef struct plob_op_info {
    const char *name;
    const char *summary;
    int nparams;
    plob_param_info params[20];
} plob_op_info;

PLOB_API int plob_op_count(void);
PLOB_API plob_op_info plob_op(int i);

/* Name of a diagnostic severity: "info", "warning", "error". */
PLOB_API const char *plob_severity_name(plob_severity s);

#ifdef __cplusplus
}
#endif

#endif
