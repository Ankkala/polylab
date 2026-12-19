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
    int transient;         /* warnings: a later step resolved it */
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

/* ------------------------------------------------------------------ running */

/* Run steps 1..last (PLOB_ALL_STEPS for all). Final-state checks (expect, self-intersection)
 * run only when the whole program ran. Never NULL unless out of memory. */
PLOB_API plob_result *plob_run(const plob_program *p, int last);
PLOB_API void plob_result_free(plob_result *r);
PLOB_API int plob_result_ok(const plob_result *r);           /* no errors */
PLOB_API int plob_result_steps_run(const plob_result *r);    /* steps completed */
PLOB_API int plob_result_diag_count(const plob_result *r);
PLOB_API const plob_diag *plob_result_diag(const plob_result *r, int i);

/* ------------------------------------------------------------------ the model */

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
} plob_mesh;

enum { PLOB_FACE_SMOOTH = 1, PLOB_FACE_HAS_UV = 2 };

PLOB_API void plob_result_mesh(const plob_result *r, plob_mesh *out);

/* Material properties (material.define); undefined materials get the defaults shown. */
typedef struct plob_material {
    const char *name;
    int defined;
    double color[3];           /* base color, linear 0..1 (default 0.8 gray) */
    double metallic;           /* default 0 */
    double roughness;          /* default 0.8 */
    double emit[3];            /* emission color, default black */
    const char *texture;       /* texture name for the consumer to resolve, or NULL */
} plob_material;
PLOB_API plob_material plob_result_material(const plob_result *r, int i); /* i < plob_mesh.nmaterials */

/* Shading normals per face corner (3 doubles per corner, aligned with face_verts). */
PLOB_API const double *plob_result_corner_normals(plob_result *r);

/* Tags: named face sets (parts). */
PLOB_API int plob_result_tag_count(const plob_result *r);
PLOB_API const char *plob_result_tag_name(const plob_result *r, int tag);
PLOB_API int plob_result_face_has_tag(const plob_result *r, int face, int tag);

/* Edge attributes of the edge between vertices a and b. */
enum { PLOB_EDGE_SHARP = 1, PLOB_EDGE_SEAM = 2, PLOB_EDGE_CREASE = 4 };
PLOB_API uint32_t plob_result_edge_flags(const plob_result *r, int a, int b);

/* Markers: named points (attachment points, pivots). */
typedef struct plob_marker {
    const char *name;
    double at[3];
    double dir[3];             /* unit, or zero when not given */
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
    const int *source_vert;    /* nverts: index into plob_mesh vertices */
    int ntris;
    const int *indices;        /* 3 * ntris, counter-clockwise from outside */
    const int *tri_face;       /* ntris: source face */
} plob_tris;
PLOB_API void plob_result_tris(plob_result *r, plob_tris *out);

/* 64-bit hash of the canonical serialization of the result (spec/output.md). Two engines agree
 * on a file exactly when they agree on this hash. Returned as 16 lowercase hex digits. */
PLOB_API const char *plob_result_hash(plob_result *r);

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
