/* Internal declarations shared by the library's source files. Not part of the public API. */
#ifndef PLOB_INTERNAL_H
#define PLOB_INTERNAL_H

/* Determinism: binary64, no contraction (see DESIGN.md). Every .c file includes this header
 * first, so the pragma covers all engine code. */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC optimize("fp-contract=off") /* GCC ignores the standard pragma */
#else
#pragma STDC FP_CONTRACT OFF
#endif
#if defined(__FAST_MATH__)
#error "PLOB3D must not be compiled with -ffast-math: results would differ between platforms"
#endif
#if defined(_MSC_VER)
#pragma fp_contract(off)
#endif

#include <setjmp.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "plob3d.h"
#include "dmath.h"

#ifndef PLOB_INTERNAL
#define PLOB_INTERNAL
#endif

#ifndef PLOB_REALLOC
#include <stdlib.h>
#define PLOB_REALLOC(p, n) realloc(p, n)
#define PLOB_FREE(p) free(p)
#endif

#if defined(__GNUC__) || defined(__clang__)
#define PL_NORETURN __attribute__((noreturn))
#define PL_PRINTF(a, b) __attribute__((format(printf, a, b)))
#else
#define PL_NORETURN
#define PL_PRINTF(a, b)
#endif

/* ------------------------------------------------------------------ memory */

PLOB_INTERNAL void *pl_realloc(void *p, size_t n); /* aborts the process only if the allocator fails */
PLOB_INTERNAL void pl_free(void *p);
PLOB_INTERNAL int pl_newcap(int cap, int need);

/* Grow a malloc'd array so it holds at least `need` elements. */
#define PL_RESERVE(T, ptr, cap, need)                                   \
    do {                                                                \
        if ((need) > (cap)) {                                           \
            int nc_ = pl_newcap((cap), (need));                         \
            (ptr) = (T *)pl_realloc((ptr), (size_t)nc_ * sizeof(T));    \
            (cap) = nc_;                                                \
        }                                                               \
    } while (0)

/* Arena: bump allocation in chained blocks; everything is freed at once (or back to a mark). */
typedef struct pl_block {
    struct pl_block *prev;
    size_t size, used;
    /* data follows, aligned */
} pl_block;

typedef struct pl_arena {
    pl_block *top;
} pl_arena;

typedef struct pl_mark {
    pl_block *top;
    size_t used;
} pl_mark;

PLOB_INTERNAL void *pl_alloc(pl_arena *a, size_t n); /* zeroed, 16-byte aligned */
PLOB_INTERNAL pl_mark pl_arena_mark(pl_arena *a);
PLOB_INTERNAL void pl_arena_reset(pl_arena *a, pl_mark m);
PLOB_INTERNAL void pl_arena_free(pl_arena *a);
PLOB_INTERNAL char *pl_strndup(pl_arena *a, const char *s, size_t n);
PLOB_INTERNAL char *pl_sprintf(pl_arena *a, const char *fmt, ...) PL_PRINTF(2, 3);

#define PL_NEW(A, T, n) ((T *)pl_alloc((A), sizeof(T) * (size_t)(n)))

/* Grow an array living in arena A so it holds at least `need` elements: a new block with the old
 * elements copied, the old block left to the arena. For arrays that live as long as their arena
 * (a result's, a program's, a material instance's), so that nothing but the arena needs freeing;
 * meshes, which grow without bound, are the one exception (malloc'd, mesh_free). */
#define PL_ARENA_RESERVE(A, T, ptr, cap, need)                            \
    do {                                                                  \
        if ((need) > (cap)) {                                             \
            int nc_ = pl_newcap((cap), (need));                           \
            T *np_ = PL_NEW((A), T, nc_);                                 \
            if ((cap) > 0) memcpy(np_, (ptr), (size_t)(cap) * sizeof(T)); \
            (ptr) = np_;                                                  \
            (cap) = nc_;                                                  \
        }                                                                 \
    } while (0)

/* Growable int array living in an arena. */
typedef struct ivec {
    int *a;
    int n, cap;
} ivec;
PLOB_INTERNAL void iv_push(pl_arena *A, ivec *v, int x);
PLOB_INTERNAL void iv_reserve(pl_arena *A, ivec *v, int need);
PLOB_INTERNAL int iv_contains(const ivec *v, int x);

/* Hash map from 64-bit keys to ints (open addressing, arena). Lookup only: iteration order is
 * never used for results. */
typedef struct imap {
    uint64_t *keys;
    int *vals;
    int cap, n;
} imap;
PLOB_INTERNAL void imap_init(pl_arena *A, imap *m, int expect);
PLOB_INTERNAL int imap_get(const imap *m, uint64_t key, int dflt);
PLOB_INTERNAL void imap_put(pl_arena *A, imap *m, uint64_t key, int val);
PLOB_INTERNAL uint64_t pl_pair_key(int a, int b); /* unordered pair */

/* Stable merge sort of ints with a comparator (ties keep input order). */
typedef int (*pl_cmp)(const void *ctx, int a, int b);
PLOB_INTERNAL void pl_sort_ints(pl_arena *A, int *v, int n, pl_cmp cmp, const void *ctx);
PLOB_INTERNAL void pl_sort_ints_asc(pl_arena *A, int *v, int n);

/* FNV-1a 64 for content hashing. */
typedef struct pl_hash {
    uint64_t h;
} pl_hash;
PLOB_INTERNAL void ph_init(pl_hash *h);
PLOB_INTERNAL void ph_bytes(pl_hash *h, const void *p, size_t n);
PLOB_INTERNAL void ph_u32(pl_hash *h, uint32_t x);
PLOB_INTERNAL void ph_f64(pl_hash *h, double x);
PLOB_INTERNAL void ph_str(pl_hash *h, const char *s);

/* ------------------------------------------------------------------ vectors
 * Every formula below is part of the spec (spec/operations.md §1.2): the order of
 * operations is fixed and nothing may be fused or reassociated. */

typedef struct v3 {
    double x, y, z;
} v3;

static inline v3 V3(double x, double y, double z) { v3 r; r.x = x; r.y = y; r.z = z; return r; }
static inline v3 v3_add(v3 a, v3 b) { return V3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline v3 v3_sub(v3 a, v3 b) { return V3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline v3 v3_scale(v3 a, double s) { return V3(a.x * s, a.y * s, a.z * s); }
static inline v3 v3_mul(v3 a, v3 b) { return V3(a.x * b.x, a.y * b.y, a.z * b.z); }
static inline v3 v3_neg(v3 a) { return V3(-a.x, -a.y, -a.z); }
static inline double v3_dot(v3 a, v3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline v3 v3_cross(v3 a, v3 b) {
    return V3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline double v3_len2(v3 a) { return v3_dot(a, a); }
static inline double v3_len(v3 a) { return dm_sqrt(v3_dot(a, a)); }
/* a + (b - a) * t */
static inline v3 v3_lerp(v3 a, v3 b, double t) {
    return V3(a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t, a.z + (b.z - a.z) * t);
}
static inline v3 v3_mid(v3 a, v3 b) { return V3((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5); }
static inline double v3_dist(v3 a, v3 b) { return v3_len(v3_sub(a, b)); }
static inline int v3_eq(v3 a, v3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }
static inline double v3_comp(v3 a, int axis) { return axis == 0 ? a.x : axis == 1 ? a.y : a.z; }
static inline void v3_setcomp(v3 *a, int axis, double s) {
    if (axis == 0) a->x = s; else if (axis == 1) a->y = s; else a->z = s;
}
/* a / |a|, or the zero vector when |a| == 0 */
PLOB_INTERNAL v3 v3_norm(v3 a);

/* 3x3 rotation matrices (row-major), built from degrees. */
typedef struct m3 {
    double m[3][3];
} m3;
PLOB_INTERNAL m3 m3_identity(void);
PLOB_INTERNAL m3 m3_axis_angle(v3 axis_unit, double deg);
PLOB_INTERNAL m3 m3_euler_xyz(v3 deg); /* rotate about X, then Y, then Z (extrinsic) */
PLOB_INTERNAL m3 m3_mul(m3 a, m3 b);
PLOB_INTERNAL v3 m3_apply(m3 r, v3 p);

/* ------------------------------------------------------------------ mesh */

enum { K_NONE = 0, K_VERT = 1, K_EDGE = 2, K_FACE = 3 };

/* Face flags */
enum { FF_SMOOTH = 1, FF_HAS_UV = 2, FF_WEIGHTED = 4, FF_HAS_COLOR = 8, FF_FAN = 16 }; /* FF_FAN: triangulated from corner 0 */
#define FF_CORNER (FF_HAS_UV | FF_HAS_COLOR) /* the corner attributes, which travel together */
#define FF_LIST (FF_CORNER | FF_FAN)         /* what a face loses when it gets other corners */
/* Edge attribute flags */
enum { EA_SHARP = 1, EA_SEAM = 2, EA_CREASE = 4 };

typedef struct edge_attr {
    int a, b; /* a < b */
    uint32_t flags;
} edge_attr;

typedef struct mesh {
    int nv, capv;
    v3 *co;

    int nf, capf;
    int *fc;          /* first corner */
    int *fn;          /* corner count */
    int *fmat;        /* material id (ctx material table) */
    uint32_t *fflags; /* FF_* */
    int tagw;         /* 64-bit words of tag bits per face */
    uint64_t *ftags;  /* nf * tagw */

    int nc, capc;     /* corner pool; may hold garbage until mesh_compact_corners */
    int *cv;          /* vertex of corner */
    double *cuv;      /* 2 per corner, valid when the face has FF_HAS_UV */
    double *ccol;     /* 4 per corner (linear RGBA), valid when the face has FF_HAS_COLOR */
    int nuvl;         /* UV layers stored: luv[1 .. nuvl-1] (layer 0, 'default', is cuv); 0 or 1: none */
    double **luv;     /* 2 per corner per other layer, valid where the face's fuvl bit is set */
    uint32_t *fuvl;   /* per face: bit k (1 <= k <= 31) when it has UVs in layer k */

    int nw, capw;
    int *wire;        /* loose edges, 2 ints each (a < b) */

    int nea, capea;
    edge_attr *ea;    /* sorted by (a, b) */

    /* selection: one kind at a time */
    int selkind;
    uint8_t *vsel;    /* nv (K_VERT) */
    uint8_t *fsel;    /* nf (K_FACE) */
    int nes, capes;
    int *esel;        /* K_EDGE: sorted pairs (a < b), 2 ints each */
    int capvs, capfs;

    /* derived adjacency, rebuilt lazily */
    int adj_valid;
    pl_arena adj_arena;
    int ne;
    int *ev;          /* 2 per edge, a < b */
    int *cedge;       /* edge of corner c -> next corner (indexed by corner pool index) */
    int *ef_off, *ef; /* edge -> faces (ascending face index) */
    int *vf_off, *vf; /* vert -> faces (ascending, unique) */
    int *ve_off, *ve; /* vert -> edges (ascending) */
    imap emap;        /* pair -> edge */
} mesh;

PLOB_INTERNAL void mesh_init(mesh *m);
PLOB_INTERNAL void mesh_free(mesh *m);
PLOB_INTERNAL void mesh_copy(mesh *dst, const mesh *src); /* dst must be initialized/empty */
PLOB_INTERNAL void mesh_touch(mesh *m);                   /* topology changed: drop adjacency */
PLOB_INTERNAL int mesh_add_vert(mesh *m, v3 p);
/* Add a face; attributes copied from face `like` (or defaults when like < 0). */
PLOB_INTERNAL int mesh_add_face(mesh *m, const int *verts, int n, int like);
PLOB_INTERNAL void mesh_set_face_verts(mesh *m, int f, const int *verts, int n); /* drops UVs and colors */
/* Corner attributes (UVs and colors): a face's, saved; and put on face g, corner k taking the
 * saved corner src[k] (src NULL: corner k), with the saved face's FF_HAS_UV / FF_HAS_COLOR, and its
 * FF_FAN when g has all of its corners, the first one first. */
typedef struct cattrs {
    uint32_t has, layers, fan;
    int n, nuvl;
    double *uv, *col, *luv; /* luv: 2 * n per layer 1 .. nuvl-1 */
} cattrs;
PLOB_INTERNAL cattrs mesh_save_cattrs(const mesh *m, pl_arena *A, int f);
PLOB_INTERNAL void mesh_put_cattrs(mesh *m, int g, const cattrs *s, const int *src);
PLOB_INTERNAL cattrs cattrs_grow(pl_arena *A, const cattrs *s, int n);        /* with room for n corners; not a fan */
PLOB_INTERNAL void cattrs_lerp(cattrs *s, int k, int a, int b, double t);     /* corner k: between corners a and b */
PLOB_INTERNAL void cattrs_mix(cattrs *s, int k, const cattrs *q, int a, int b, int c, double wb, double wc); /* corner k of s: q's a + (b - a) wb + (c - a) wc */
PLOB_INTERNAL void cattrs_mean(cattrs *s, int k, int n);                      /* corner k: the mean of corners 0 .. n-1 */
PLOB_INTERNAL void mesh_start_face_at(mesh *m, pl_arena *A, int f, int k); /* corner k becomes the first */
PLOB_INTERNAL void mesh_swap_corners(mesh *m, int ca, int cb); /* the attributes of two corners (pool indices) */
PLOB_INTERNAL void mesh_ensure_uvl(mesh *m, int k);  /* storage for UV layer k (>= 1) */
PLOB_INTERNAL void mesh_swap_uvl(mesh *m, int k);    /* exchange layer k with layer 0 (cuv, FF_HAS_UV) */
PLOB_INTERNAL void mesh_add_wire(mesh *m, int a, int b);
PLOB_INTERNAL void mesh_ensure_tagw(mesh *m, int ntags);
PLOB_INTERNAL int mesh_face_has_tag(const mesh *m, int f, int tag);
PLOB_INTERNAL void mesh_face_set_tag(mesh *m, int f, int tag, int on);
static inline int mesh_fv(const mesh *m, int f, int i) { return m->cv[m->fc[f] + i]; }
static inline const int *mesh_fverts(const mesh *m, int f) { return m->cv + m->fc[f]; }

/* Delete: faces with fdead[f] set, wires with wdead set, vertices with vdead set (which must not
 * be used by surviving faces or wires). Survivors keep their relative order. Any of the arrays
 * may be NULL. Selection, edge attributes are remapped; vmap/fmap (if non-NULL, sized to the
 * old counts) receive old -> new indices (-1 for deleted). */
PLOB_INTERNAL void mesh_delete(mesh *m, pl_arena *A, const uint8_t *vdead, const uint8_t *fdead,
                               const uint8_t *wdead, int *vmap, int *fmap);
/* Delete vertices used by no face and no wire. */
PLOB_INTERNAL void mesh_drop_unused_verts(mesh *m, pl_arena *A);
PLOB_INTERNAL void mesh_compact_corners(mesh *m);

PLOB_INTERNAL void mesh_adj(mesh *m); /* build adjacency if needed */
PLOB_INTERNAL int mesh_edge(mesh *m, int a, int b); /* edge index or -1 (adjacency must be valid) */
static inline int mesh_edge_nfaces(const mesh *m, int e) { return m->ef_off[e + 1] - m->ef_off[e]; }
/* corner index within face f of vertex v, or -1 */
PLOB_INTERNAL int mesh_face_corner(const mesh *m, int f, int v);
/* 1 if face f contains the directed edge a -> b */
PLOB_INTERNAL int mesh_face_has_directed(const mesh *m, int f, int a, int b);

/* Geometry of faces (spec-defined formulas). */
PLOB_INTERNAL v3 mesh_face_newell(const mesh *m, int f);  /* unnormalized, |n| = 2 * area */
PLOB_INTERNAL v3 mesh_face_normal(const mesh *m, int f);
PLOB_INTERNAL v3 mesh_face_center(const mesh *m, int f);
PLOB_INTERNAL double mesh_face_area(const mesh *m, int f);
PLOB_INTERNAL v3 newell_of(const v3 *pts, int n);

/* Edge attributes */
PLOB_INTERNAL uint32_t mesh_edge_flags(const mesh *m, int a, int b);
PLOB_INTERNAL void mesh_set_edge_flags(mesh *m, int a, int b, uint32_t set, uint32_t clear);

/* Selection helpers */
PLOB_INTERNAL void sel_clear(mesh *m, int kind);
PLOB_INTERNAL void sel_faces(mesh *m, pl_arena *A, const int *faces, int n);
PLOB_INTERNAL void sel_verts(mesh *m, pl_arena *A, const int *verts, int n);
PLOB_INTERNAL void sel_edges(mesh *m, pl_arena *A, const int *pairs, int n); /* n pairs */
PLOB_INTERNAL void sel_sync_sizes(mesh *m);
PLOB_INTERNAL int sel_count(const mesh *m);
PLOB_INTERNAL int sel_has_edge(const mesh *m, int a, int b);
/* Derived sets in ascending order. */
PLOB_INTERNAL ivec sel_face_list(mesh *m, pl_arena *A);   /* faces fully covered by the selection */
PLOB_INTERNAL ivec sel_vert_list(mesh *m, pl_arena *A);   /* vertices touched */
PLOB_INTERNAL ivec sel_edge_list(mesh *m, pl_arena *A);   /* edge indices (adjacency) */

/* Token codes (lexer), also used as operator codes in expressions. */
enum {
    TK_EOF = 0, TK_NL, TK_NUM, TK_STR, TK_ID,
    TK_LP, TK_RP, TK_LB, TK_RB, TK_LC, TK_RC, TK_COMMA, TK_COLON, TK_DOT,
    TK_PLUS, TK_MINUS, TK_STAR, TK_SLASH, TK_PCT,
    TK_LT, TK_GT, TK_LE, TK_GE, TK_EQ, TK_NE, TK_ASSIGN, TK_ARROW,
    /* keyword operators (from identifiers) */
    TK_AND, TK_OR, TK_NOT
};

/* ------------------------------------------------------------------ values and the program */

typedef enum vkind {
    V_NONE, V_NUM, V_BOOL, V_STR, V_LIST, V_REC, V_FUNC, V_BUILTIN, V_ELEM, V_METHOD,
    V_FIELD               /* material files: a node of the field graph (mat.c) */
} vkind;

/* A node of a material's field graph (spec/materials.md, mat.c). */
typedef struct fnode {
    int op;               /* FN_* (mat.c) */
    int nc;               /* components: 1 gray, 2 vector, 3 color */
    int raster;           /* lives on the evaluation grid: needs neighbours, or derived from one */
    int nin;
    struct fnode *in[4];
    double p[8];          /* numeric parameters */
    int ip[6];            /* whole-number parameters */
    const double *table;  /* curve points, gradient colors */
    int ntable;
    const char *str;      /* image path */
    int line, col;
    int uid;              /* index among the instance's nodes (mat.c) */
} fnode;

struct expr;
struct env;
struct vlist;
struct vrec;

typedef struct lambda {
    int nparams;
    const char **params;
    struct expr *body;
    struct env *env;
} lambda;

typedef struct value {
    vkind k;
    union {
        double n;
        int b;
        const char *s;
        struct vlist *l;
        struct vrec *r;
        lambda *fn;
        int builtin;
        struct { int kind, idx; } el;
        struct { int kind, idx, method; } me;
        fnode *f;
    } u;
} value;

typedef struct vlist {
    int n;
    value *items;
} vlist;

typedef struct vrec {
    int n;
    const char **keys;
    value *vals;
} vrec;

typedef struct env {
    struct env *parent;
    int n;
    const char **names;
    value *vals;
} env;

typedef enum ekind {
    E_NUM, E_STR, E_BOOL, E_NAME, E_LIST, E_REC, E_MEMBER, E_INDEX, E_CALL, E_UNARY, E_BINARY, E_LAMBDA
} ekind;

typedef struct expr {
    ekind k;
    int line, col;
    int op;               /* token code for unary/binary */
    double num;
    const char *str;      /* string literal, name, member name */
    struct expr *a, *b;   /* operands / object / callee */
    int n;                /* list items, call args, record fields, lambda params */
    struct expr **items;
    const char **keys;    /* record keys, lambda params */
} expr;

typedef struct arg {
    const char *name;     /* NULL for positional */
    expr *e;
    int line, col;
} arg;

typedef enum skind {
    S_LET, S_OP,
    S_PARAM,              /* param name = value, options: name, init, args */
    S_MAT                 /* a material file's `graph` or `output`: name, args */
} skind;

typedef struct stmt {
    skind k;
    int line, col, end_line;
    const char *name;     /* let: bound name; op: operation name */
    expr *init;           /* let: the value expression */
    int op;               /* op: index into the op table */
    int nargs;
    arg *args;
    /* bound arguments (filled at load time) */
    value *bound;
    uint8_t *given;
    int step;             /* op: 1-based step number */
} stmt;

typedef struct pl_param {
    const char *name;
    int nc, is_switch, has_range, overridden;
    double v[3], range[2];
    int line;
} pl_param;

typedef struct program {
    pl_arena arena;
    const char *filename;
    const char *src;
    size_t srclen;
    char version[16];
    int kind;             /* PL_PROG_MODEL or PL_PROG_MATERIAL */
    int nstmts;
    stmt **stmts;
    int nsteps;
    stmt **steps;         /* op statements in order */
    env *globals;
    int nrefs, caprefs;   /* references to other files, in text order (spec/files.md) */
    plob_reference *refs;
    /* a model's params (`param`), and the values a referencing file gives them (bound in their
     * place by pl_bind_program) */
    int nparams, capparams;
    struct pl_param *params;
    int nover;
    const char **ov_names;
    int *ov_nc;
    double *ov_vals;      /* 3 per override */
    /* diagnostics from loading */
    int ndiags, capdiags;
    plob_diag *diags;
    int ok;
} program;

/* ------------------------------------------------------------------ operations table */

typedef enum ptype {
    T_ANY, T_NUM, T_INT, T_BOOL, T_STR, T_ENUM, T_VEC2, T_VEC3, T_NUM_OR_VEC3, T_NUM_OR_VEC2,
    T_DIR, T_AXIS, T_POINT_OR_CURSOR, T_POINTS, T_PRED, T_NUMS, T_STRS, T_REC, T_INT_OR_VEC3,
    T_PIVOT, T_PAIRS, T_INT_OR_VEC2, T_RECT, T_VEC2S, T_OUTLINES, T_FACES, T_LINE, T_LINES,
    T_RECTS, T_OUTLINE_OR_LIST, T_COLORS, T_DIRS,
    T_PATH                /* a string literal naming another file (spec/files.md) */
} ptype;

enum { P_POS = 1, P_REQ = 2 };

typedef struct pdef {
    const char *name;
    uint8_t type;
    uint8_t flags;
    const char *enums;    /* T_ENUM: "a|b|c" */
} pdef;

struct pl_ctx;
typedef void (*op_fn)(struct pl_ctx *c, const value *a, const uint8_t *given);

#define PL_MAX_PARAMS 20
typedef struct opdef {
    const char *name;
    op_fn run;
    int pred_kind;        /* element kind `where:` predicates receive (K_*), 0 if none */
    const char *summary;
    pdef params[PL_MAX_PARAMS];
} opdef;

PLOB_INTERNAL const opdef *ops_table(int *n);
PLOB_INTERNAL int ops_find(const char *name);
PLOB_INTERNAL int op_param_index(const opdef *d, const char *name);

/* ------------------------------------------------------------------ run context */

typedef struct marker {
    const char *name;
    v3 at, dir;
    int obj;              /* the object it belongs to (c->objs index) */
    const plob_value *props; /* a record, or NULL */
} marker;

typedef struct matdef {
    int defined;
    v3 color;
    double metallic, roughness;
    v3 emit;
    int texture;          /* index into the texture table, or -1 */
    const char *alpha;    /* "opaque", "cutout" (alpha-tested) or "blend" */
    /* a material file (material.define from:): path as written, the loaded file with its params,
     * its tile, and the params given, sorted by name (for the hash) */
    const char *file;
    plob_mat *mat;
    int mat_borrowed;     /* mat belongs to an imported model's result */
    const char *origin;   /* the id of the file that defined it, NULL for this file */
    const char *origin_name; /* its name there (before an import's prefix), NULL: its name */
    const char *origin_path; /* the import that brought it, as written in this file (hashed) */
    /* material.animate */
    int anim;             /* PLOB_ANIM_* */
    double scroll[2];
    int nframes;
    plob_uv_frame *frames;
    double tile[2];
    int nparams;
    const char **pnames;
    int *pncomp;
    double *pvals;        /* 3 per param */
} matdef;

typedef struct pl_texture {
    const char *name;
    const char *file;     /* NULL: produced by a bake */
    int w, h;             /* declared size, 0 when not given */
    double tile[2];       /* meters per repeat for world projections */
    int baked;
    const char *origin;   /* the id of the file that declared it, NULL for this file */
    const char *origin_name; /* its name there (before an import's prefix), NULL: name */
    const char *origin_path; /* the import that brought it, as written in this file (hashed) */
    int linear;           /* space: 'linear' (else sRGB) */
    int key;              /* transparent palette index, or -1 */
} pl_texture;

enum { PL_OBJ_MESH = 0, PL_OBJ_INSTANCE = 1 };

typedef struct pl_object {
    const char *name;
    int exported;
    mesh m;               /* holds the mesh while the object isn't current (the current one is
                             in pl_ctx.m) */
    int kind;             /* PL_OBJ_* */
    double xf[12];        /* the object's transform, 3x4 row-major (identity for meshes) */
    /* an instance: the model it places (path as written, the host's id, the params given sorted
     * by name), and that model's result (owned by the run's reference cache) */
    const char *ref_path, *ref_id;
    int nparams;
    const char **pnames;
    int *pncomp;
    double *pvals;
    plob_result *ref;
    /* validation: the keys of its issues when it was last checked (sorted), but the overlaps' */
    uint64_t *vkeys;
    int (*velems)[2];     /* and what they are of: an element, or an edge's two vertices */
    int nvkeys, capvkeys, capvelems;
} pl_object;


/* A recorded bake: snapshots of the target object (with its owner faces) and of the source
 * object as they were at the bake step. Computed later by plob_bake (bake.c). */
typedef struct pl_bake {
    int texture;
    const char *map;      /* "lit" "albedo" "ao" "normal" */
    int source_obj, target_obj;
    int step;
    mesh low, high;       /* snapshots */
    int nowners;
    int *owners;          /* faces of `low` that own texels, ascending */
    /* lighting and sampling */
    v3 sun;               /* direction toward the sun, unit */
    v3 sun_color, sky_color, ground_color;
    double sun_angle;     /* angular diameter, degrees (soft shadows) */
    double ao_distance;
    int samples;          /* rays per texel for sky/AO */
    int supersample;      /* texel subdivisions per axis */
    double cage;          /* how far rays start outside the low surface, meters */
    double reach;         /* how far behind the low surface they search, meters */
    int padding;          /* texels of edge padding */
    uint64_t seed;
    int floor;            /* a ground plane under the source shadows and occludes */
    double range[2];      /* map 'height': meters written as 0 .. 1 */
} pl_bake;

typedef struct group {
    const char *name;
    int kind;
    ivec items;           /* faces / verts; edges as vertex pairs */
} group;

struct wdiag {
    int diag, n;
    int obj;        /* the object checked */
    int overlap;    /* its keys are overlaps' */
    uint64_t *keys;
};

/* An overlap there is: its key, and the objects of the two faces (validate.c). */
typedef struct overlap_key {
    uint64_t key;
    int a, b;
    int face;       /* a's */
    int region;     /* where, an index into pl_ctx.regions, or -1 */
} overlap_key;
/* The piece of a plane two triangles share. */
typedef struct region {
    int n;
    v3 p[8], normal;
} region;

typedef struct pl_ctx {
    jmp_buf jb;
    int failed;
    const program *prog;
    const stmt *cur;
    int step;
    pl_arena scratch;     /* per-step temporaries */
    pl_arena keep;        /* lives as long as the result */
    mesh m;               /* the current object's mesh */

    /* objects (objs[curobj].m is unused while that object is current) */
    int nobjs, capobjs, curobj;
    pl_object *objs;

    int ntextures, captextures;
    pl_texture *textures;

    int nbakes, capbakes;
    pl_bake *bakes;

    /* name tables */
    int nmats, capmats;
    const char **mats;
    int ntags, captags;
    const char **tags;
    int nuvl, capuvl;
    const char **uvls;  /* UV layer names; 0 is 'default' */
    int uvl_active;     /* the layer UV operations write (`uv.layer`) */
    int uvl_swapped;    /* during a UV step: the layer swapped into layer 0's place, or 0 */
    ivec uv_near;       /* during a UV step: the faces its near: found, which mirror editing then mirrors */
    int capmatdefs;
    matdef *matdefs;  /* parallel to mats */

    v3 cursor;
    uint64_t seed;
    const char *matversion; /* the version of the run's material files (one per run) */
    plob_refs *refs; /* models this run references (shared with nested runs) */
    int sym_axis;     /* mirror editing (`symmetry`): plane axis = sym_at, or -1 when off */
    double sym_at;

    /* groups an operation exposes for select.last (scratch-allocated in `keep` per step) */
    int ngroups;
    group groups[8];
    pl_arena group_arena;

    /* expectations */
    int expect_closed;
    int max_tris;
    int napart;
    const char *apart[64][2];
    int nallow;
    const char *allow[32];

    int nmarkers, capmarkers;
    marker *markers;

    /* diagnostics */
    int ndiags, capdiags;
    plob_diag *diags;
    int nerrors;

    /* validation: the overlaps there are now, and the keys behind each warning so warnings that
     * later steps resolved can be marked transient. Each object has its other issues' keys. */
    overlap_key *overlaps;
    int noverlaps, capoverlaps;
    region *regions; /* malloc'd */
    int nregions;
    struct wdiag *wdiags;
    int nwdiags, capwdiags;
    /* the mesh as it was last checked after a step, in one block, or NULL: most steps select, tag,
     * paint or map, and leave the checks nothing new to find (validate.c) */
    unsigned char *checked;
    size_t capchecked;
    int checked_obj;      /* whose mesh it was */
    uint8_t *touching;    /* its faces that crossed or overlapped others, malloc'd */
    int *old_island;      /* its vertices' parts, malloc'd */
} pl_ctx;

PLOB_INTERNAL void pl_fail(pl_ctx *c, const char *code, const char *fmt, ...) PL_NORETURN PL_PRINTF(3, 4);
PLOB_INTERNAL void pl_fail_at(pl_ctx *c, int line, int col, const char *code, const char *fmt, ...) PL_NORETURN PL_PRINTF(5, 6);
PLOB_INTERNAL plob_diag *pl_diag(pl_ctx *c, int severity, const char *code, const char *fmt, ...) PL_PRINTF(4, 5);
PLOB_INTERNAL void pl_diag_elems(pl_ctx *c, plob_diag *d, int kind, const int *items, int n);
PLOB_INTERNAL int pl_material(pl_ctx *c, const char *name);
PLOB_INTERNAL int pl_texture_find(const pl_ctx *c, const char *name);
PLOB_INTERNAL pl_ctx *pl_result_ctx(plob_result *r); /* engine.c */
/* Resolve `path` (as written in the root file) and fetch its bytes through the result's host:
 * a copy in *data (free with pl_free). 0 on failure, with a message (engine.c). */
PLOB_INTERNAL int pl_result_has_host(const plob_result *r);
PLOB_INTERNAL const plob_host *pl_result_host(const plob_result *r); /* NULL without one */
PLOB_INTERNAL int pl_result_resolve(plob_result *r, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen);
PLOB_INTERNAL int pl_result_fetch(plob_result *r, const char *from, const char *path, uint8_t **data, size_t *size, char *id,
                                  size_t idlen, char *err, size_t errlen); /* from: the referencing file's id, NULL for the root */
PLOB_INTERNAL plob_result *pl_ctx_result(pl_ctx *c);     /* the result a running context belongs to */
PLOB_INTERNAL const char *pl_mat_version(const plob_mat *m); /* mat.c */
/* refs.c: imports and instances (spec/operations.md) */
PLOB_INTERNAL plob_refs *pl_refs_begin(plob_refs *rc, const program *root); /* rc, or NULL if it can't be this run's */
PLOB_INTERNAL int pl_instance_allows(const char *opname);
PLOB_INTERNAL int pl_instance_transform(pl_ctx *c, const char *opname);
PLOB_INTERNAL void pl_import(pl_ctx *c, int obj, const char *path);
PLOB_INTERNAL void pl_append_objects(pl_ctx *c, const int *srcs, int n);
PLOB_INTERNAL void pl_object_identity(double *xf);
PLOB_INTERNAL int pl_add_object(pl_ctx *c, const char *name);
/* run a referenced program inside a run (engine.c) */
PLOB_INTERNAL plob_result *pl_run_nested(const plob_program *p, const plob_host *host, plob_refs *rc);
PLOB_INTERNAL const program *pl_program_of(const plob_program *p);
PLOB_INTERNAL plob_program *pl_load_with(const char *src, size_t len, const char *filename, int nover, const char *const *names,
                                         const int *nc, const double *vals);
PLOB_INTERNAL int pl_result_visible_index(const plob_result *r, int obj); /* c->objs index -> object index, or -1 */
PLOB_INTERNAL pl_arena *pl_result_out(plob_result *r);
PLOB_INTERNAL void **pl_result_flat(plob_result *r);
PLOB_INTERNAL const mesh *pl_object_mesh(const pl_ctx *c, int obj);
PLOB_INTERNAL void pl_switch_object(pl_ctx *c, int obj);
/* meters per texture repeat for world-space UV projections of face f (its material's texture's
 * tile, or 1 m) */
PLOB_INTERNAL void pl_face_tile(const pl_ctx *c, const mesh *m, int f, double *tu, double *tv);
/* Per vertex of the current mesh, its mirror twin across axis = at (spec/operations.md 2.22): of the
 * vertices within 1e-6 (each coordinate) of its mirror image, the lowest index in its own island,
 * else the lowest index; -1 if none (ops_xform.c). */
PLOB_INTERNAL void pl_mirror_twins(pl_ctx *c, int axis, double at, int *twin);
/* The face using the mirror twins of all of f's corners, with f's corner count: the first, ascending,
 * of the faces of the twin of f's first corner; f itself for a face symmetric across the plane; -1
 * if a corner has no twin or there is no such face (spec/operations.md 2.23; ops_xform.c). */
PLOB_INTERNAL int pl_mirror_face(mesh *m, const int *twin, int f);
/* Mirror editing after a UV operation (ops_xform.c) */
PLOB_INTERNAL void pl_symmetry_uvs(pl_ctx *c, int axis, double at);
/* Mirror editing (`symmetry`) around a vertex-moving operation: before and after it (ops_xform.c) */
typedef struct pl_symmetry pl_symmetry;
PLOB_INTERNAL pl_symmetry *pl_symmetry_begin(pl_ctx *c, int axis, double at);
PLOB_INTERNAL void pl_symmetry_end(pl_ctx *c, pl_symmetry *s);
PLOB_INTERNAL int pl_tag(pl_ctx *c, const char *name, int create);
PLOB_INTERNAL int pl_uv_layer(pl_ctx *c, const char *name, int create); /* index in the layer table, or -1 */
PLOB_INTERNAL void pl_set_group(pl_ctx *c, const char *name, int kind, const int *items, int n);
PLOB_INTERNAL void pl_clear_groups(pl_ctx *c);

/* ------------------------------------------------------------------ front end */

enum { PL_PROG_MODEL, PL_PROG_MATERIAL };
PLOB_INTERNAL program *pl_parse(const char *src, size_t len, const char *filename);
PLOB_INTERNAL program *pl_parse_kind(const char *src, size_t len, const char *filename, int kind);
PLOB_INTERNAL void prog_diag(program *p, int severity, const char *code, int line, int col, const char *fmt, ...) PL_PRINTF(6, 7);
PLOB_INTERNAL void pl_bind_program(program *p); /* evaluate lets and op arguments */

/* Evaluation. Errors longjmp through the ctx (run time) or the program's load context. */
typedef struct pl_eval {
    jmp_buf *jb;
    pl_arena *A;
    pl_ctx *ctx;          /* run time only (element access); NULL at load time */
    char *err;            /* message buffer on failure */
    /* written just before a longjmp and read after it: volatile, or the reader may see a stale
     * register copy (C11 7.13.2.1) */
    volatile int err_line, err_col;
    const char *volatile err_code;
    int depth;
    void *mat;            /* a material being instantiated (mat.c), or NULL */
} pl_eval;

/* Fail the evaluation (longjmp to E->jb) with a message and an error code (NULL: "type"). */
PLOB_INTERNAL void pl_eval_error(pl_eval *E, int line, int col, const char *code, const char *fmt, ...) PL_NORETURN PL_PRINTF(5, 6);
/* Evaluate with E->jb set here: 0 on failure (message in E->err, position in E->err_line/col). */
PLOB_INTERNAL int pl_eval_guarded(pl_eval *E, const struct expr *e, struct env *scope, value *out);
/* What is wrong with a path to another file (spec/files.md), or NULL (eval.c). */
PLOB_INTERNAL const char *pl_path_problem(const char *s);
/* Material files (mat.c): field values in expressions */
PLOB_INTERNAL value pl_field_binop(pl_eval *E, int op, value a, value b, int line, int col);
PLOB_INTERNAL value pl_field_neg(pl_eval *E, value a, int line, int col);
PLOB_INTERNAL value pl_field_builtin(pl_eval *E, const char *name, const value *a, int n, int line, int col);
PLOB_INTERNAL value pl_field_member(pl_eval *E, value f, const char *name, int line, int col);
/* A call of a material node (noise.fbm, mix, ...): 1 and the value, or 0 if `e` isn't one. */
PLOB_INTERNAL int pl_mat_call(pl_eval *E, const struct expr *e, struct env *scope, value *out);
PLOB_INTERNAL int pl_mat_name(pl_eval *E, const char *name, value *out);

PLOB_INTERNAL value pl_eval_expr(pl_eval *E, const expr *e, env *scope);
PLOB_INTERNAL value pl_call(pl_eval *E, value fn, const value *args, int nargs, int line, int col);
PLOB_INTERNAL int pl_truthy_texel(pl_eval *E, value fn, double u, double v, int line, int col); /* a predicate of [u, v] */
PLOB_INTERNAL int pl_truthy_pred(pl_eval *E, value fn, int kind, int idx, int line, int col);
PLOB_INTERNAL const char *pl_vkind_name(vkind k);
PLOB_INTERNAL void pl_value_str(value v, char *buf, size_t n);

/* Typed accessors for bound arguments (load-time checked, so they don't fail). */
PLOB_INTERNAL double av_num(const value *v);
PLOB_INTERNAL v3 av_vec3(const value *v);
PLOB_INTERNAL int av_is_list(const value *v);

/* Direction strings: '+x' '-x' 'x' ... -> unit vector; vec3 values normalized. */
PLOB_INTERNAL int pl_parse_dir(const char *s, v3 *out);
PLOB_INTERNAL v3 av_dir(const value *v);
PLOB_INTERNAL int av_axis(const value *v); /* 'x' 'y' 'z' -> 0 1 2 */

/* ------------------------------------------------------------------ operations (ops_*.c) */

PLOB_INTERNAL void validate_mesh(pl_ctx *c, int final);
PLOB_INTERNAL void resolve_warnings(pl_ctx *c); /* at the end: mark those whose issues are gone */
PLOB_INTERNAL int mesh_find_regions(mesh *m, pl_arena *A, const int *faces, int n, int **region_of);
PLOB_INTERNAL int mesh_islands(mesh *m, pl_arena *A, int **island_of_vert);
/* Two faces that overlap in one plane: objects (c->objs) and faces, a's before b's. */
typedef struct face_pair {
    int oa, fa, ob, fb;
    int ta, tb;     /* the triangles, in the order they were looked at */
} face_pair;
/* The current object's faces that cross others of their part (flagged in crossing), and the pairs
 * of its faces with each other's and other exported objects' that overlap: *pairs, in scratch.
 * Only pairs with one of the faces in `asked` (NULL: all) are looked for. With MAX_REGIONS pairs or
 * fewer, *where has the piece each pair shares, else it is NULL. */
#define MAX_REGIONS 1000
PLOB_INTERNAL int find_contacts(pl_ctx *c, const uint8_t *asked, uint8_t *crossing, face_pair **pairs, region **where);
PLOB_INTERNAL int find_clash(mesh *m, pl_arena *A, int tag_a, int tag_b, v3 *at);

/* Topology walkers (walk.c) */
typedef struct chain {
    int closed;
    ivec verts;
} chain;
PLOB_INTERNAL int chains_from_edges(pl_arena *A, const int *pairs, int npairs, chain **out);

#endif
