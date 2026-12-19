/* Material files (spec/materials.md): a graph of image operations over one tile of a tiling PBR
 * material. Loading evaluates the file's statements into a graph of field nodes; evaluating the
 * graph on a grid gives the channel images.
 *
 * Determinism: every field-valued operation rounds its result to binary32, texel by texel, so any
 * evaluation order gives the same values. Arithmetic inside a node is binary64 with dm_*. A value
 * that isn't finite in binary32 becomes 0. */
#include "internal.h"

#include <stdarg.h>
#include <stdio.h>

/* ------------------------------------------------------------------ nodes */

enum {
    FN_CONST, FN_POSX, FN_POSY,
    FN_ADD, FN_SUB, FN_MUL, FN_DIV, FN_MOD, FN_LT, FN_GT, FN_LE, FN_GE, FN_NEG,
    FN_FN1, FN_POW, FN_ATAN2, FN_MIN, FN_MAX, FN_CLAMP, FN_MIX, FN_HYPOT,
    FN_COMP, FN_PACK,
    FN_VALUE, FN_PERLIN, FN_FBM, FN_CELLS, FN_WHITE, FN_BRICKS, FN_PGRADIENT,
    FN_LEVELS, FN_CURVE, FN_GRADIENT, FN_BLEND, FN_RANDOM,
    FN_WARP, FN_TRANSFORM, FN_TILE, FN_SAMPLE,
    FN_BLURX, FN_BLURY, FN_NORMAL, FN_AO, FN_IMAGE
};
enum { F1_ABS, F1_SQRT, F1_FLOOR, F1_CEIL, F1_ROUND, F1_TRUNC, F1_SIGN, F1_EXP, F1_LOG, F1_SIND, F1_COSD, F1_TAND, F1_ASIND, F1_ACOSD, F1_ATAND };
enum { BM_MULTIPLY, BM_SCREEN, BM_OVERLAY, BM_ADD, BM_SUBTRACT, BM_LIGHTEN, BM_DARKEN, BM_DIFFERENCE };
/* outputs of the record-valued generators */
enum { CELL_DISTANCE, CELL_EDGE, CELL_ID };
enum { BR_HEIGHT, BR_MORTAR, BR_EDGE, BR_ID, BR_X, BR_Y };

typedef struct matinst {
    pl_arena A;
    const char *name;
    double W, H, texel, hlo, hhi;
    fnode *out[PLOB_CH_COUNT];
    int given[PLOB_CH_COUNT];
    int nlets, caplets;
    const char **let_names;
    fnode **let_nodes;
    int nrefs, caprefs;
    plob_reference *refs;
    /* generators seen, for the shared-seed warning */
    int ngen, capgen;
    fnode **gens;
    int nnodes;           /* nodes made, for their uids */
} matinst;

typedef struct mparam {
    const char *name;
    int ncomp, is_switch, has_range, overridden;
    double value[3], range[2];
} mparam;

struct plob_mat {
    program *p;
    matinst *inst;
    int nparams, capparams;
    mparam *params;
    int ndiags, capdiags, nerrors;
    plob_diag *diags;
};

/* the instantiation in progress (pl_eval.mat) */
typedef struct mbuild {
    plob_mat *m;
    matinst *in;
} mbuild;

static fnode *fn_new(pl_eval *E, int op, int nc, int line, int col) {
    fnode *n = PL_NEW(E->A, fnode, 1);
    n->op = op;
    n->nc = nc;
    n->line = line;
    n->col = col;
    n->uid = ((mbuild *)E->mat)->in->nnodes++;
    return n;
}

/* a copy of a generator node selecting another of its outputs */
static fnode *fn_clone(pl_eval *E, const fnode *n, int output) {
    fnode *c = fn_new(E, n->op, n->nc, n->line, n->col);
    int uid = c->uid;
    *c = *n;
    c->uid = uid;
    c->ip[4] = output;
    return c;
}

static fnode *fn_const(pl_eval *E, const double *v, int nc, int line, int col) {
    fnode *n = fn_new(E, FN_CONST, nc, line, col);
    int i;
    for (i = 0; i < nc; i++) n->p[i] = v[i];
    return n;
}

static void fn_link(fnode *n, int k, fnode *in) {
    n->in[k] = in;
    if (k + 1 > n->nin) n->nin = k + 1;
    if (in->raster) n->raster = 1;
}

/* A field from a field, a number or a numeric list of 2 or 3 (a constant field); NULL otherwise. */
static fnode *fn_of(pl_eval *E, value v, int line, int col) {
    double c[3];
    int i;
    if (v.k == V_FIELD) return v.u.f;
    if (v.k == V_NUM) return fn_const(E, &v.u.n, 1, line, col);
    if (v.k == V_BOOL) {
        c[0] = v.u.b ? 1 : 0;
        return fn_const(E, c, 1, line, col);
    }
    if (v.k == V_LIST && (v.u.l->n == 2 || v.u.l->n == 3)) {
        int fields = 0;
        for (i = 0; i < v.u.l->n; i++) {
            if (v.u.l->items[i].k == V_FIELD && v.u.l->items[i].u.f->nc == 1) fields = 1;
            else if (v.u.l->items[i].k != V_NUM) return NULL;
            else c[i] = v.u.l->items[i].u.n;
        }
        if (fields) { /* [r, g, b] of gray fields and numbers: a color (or vector) field */
            fnode *n = fn_new(E, FN_PACK, v.u.l->n, line, col);
            for (i = 0; i < v.u.l->n; i++)
                fn_link(n, i, v.u.l->items[i].k == V_FIELD ? v.u.l->items[i].u.f : fn_const(E, &c[i], 1, line, col));
            return n;
        }
        return fn_const(E, c, v.u.l->n, line, col);
    }
    return NULL;
}

static fnode *fn_need(pl_eval *E, value v, int line, int col, const char *what) {
    fnode *f = fn_of(E, v, line, col);
    if (!f) pl_eval_error(E, line, col, NULL, "%s must be a field, a number or a color, not a %s", what, pl_vkind_name(v.k));
    return f;
}

static value fn_value(fnode *f) {
    value v;
    v.k = V_FIELD;
    v.u.f = f;
    return v;
}

/* the result's components when combining a and b texel by texel */
static int fn_combine_nc(pl_eval *E, const fnode *a, const fnode *b, int line, int col) {
    if (a->nc == b->nc || b->nc == 1) return a->nc;
    if (a->nc == 1) return b->nc;
    pl_eval_error(E, line, col, NULL, "can't combine a field of %d components with one of %d", a->nc, b->nc);
}

value pl_field_binop(pl_eval *E, int op, value a, value b, int line, int col) {
    fnode *fa = fn_of(E, a, line, col), *fb = fn_of(E, b, line, col), *n;
    int fop;
    if (!fa || !fb)
        pl_eval_error(E, line, col, NULL, "can't combine a %s with a %s", pl_vkind_name(a.k), pl_vkind_name(b.k));
    switch (op) {
    case TK_PLUS: fop = FN_ADD; break;
    case TK_MINUS: fop = FN_SUB; break;
    case TK_STAR: fop = FN_MUL; break;
    case TK_SLASH: fop = FN_DIV; break;
    case TK_PCT: fop = FN_MOD; break;
    case TK_LT: fop = FN_LT; break;
    case TK_GT: fop = FN_GT; break;
    case TK_LE: fop = FN_LE; break;
    case TK_GE: fop = FN_GE; break;
    default:
        pl_eval_error(E, line, col, NULL, "this operator doesn't work on fields (compare with <, >, <=, >=; combine masks with min and max)");
    }
    if (fop >= FN_LT && fop <= FN_GE && (fa->nc != 1 || fb->nc != 1))
        pl_eval_error(E, line, col, NULL, "only gray fields can be compared");
    n = fn_new(E, fop, fop >= FN_LT && fop <= FN_GE ? 1 : fn_combine_nc(E, fa, fb, line, col), line, col);
    fn_link(n, 0, fa);
    fn_link(n, 1, fb);
    return fn_value(n);
}

value pl_field_neg(pl_eval *E, value a, int line, int col) {
    fnode *n = fn_new(E, FN_NEG, a.u.f->nc, line, col);
    fn_link(n, 0, a.u.f);
    return fn_value(n);
}

value pl_field_builtin(pl_eval *E, const char *name, const value *a, int n, int line, int col) {
    static const char *const f1[] = {"abs", "sqrt", "floor", "ceil", "round", "trunc", "sign", "exp", "log",
                                     "sind", "cosd", "tand", "asind", "acosd", "atand", NULL};
    fnode *r;
    int i;
    for (i = 0; f1[i]; i++)
        if (!strcmp(name, f1[i])) {
            fnode *x = fn_need(E, a[0], line, col, "the argument");
            r = fn_new(E, FN_FN1, x->nc, line, col);
            r->ip[0] = i;
            fn_link(r, 0, x);
            return fn_value(r);
        }
    if (!strcmp(name, "pow") || !strcmp(name, "atan2d") || !strcmp(name, "hypot")) {
        fnode *x = fn_need(E, a[0], line, col, "the first argument"), *y = fn_need(E, a[1], line, col, "the second argument");
        if (n != 2) pl_eval_error(E, line, col, NULL, "%s takes two arguments here", name);
        r = fn_new(E, name[0] == 'p' ? FN_POW : name[0] == 'a' ? FN_ATAN2 : FN_HYPOT, fn_combine_nc(E, x, y, line, col), line, col);
        fn_link(r, 0, x);
        fn_link(r, 1, y);
        return fn_value(r);
    }
    if (!strcmp(name, "min") || !strcmp(name, "max")) {
        fnode *acc;
        if (n < 2) pl_eval_error(E, line, col, NULL, "%s of fields takes two or more", name);
        acc = fn_need(E, a[0], line, col, "the argument");
        for (i = 1; i < n; i++) {
            fnode *y = fn_need(E, a[i], line, col, "the argument");
            r = fn_new(E, name[1] == 'i' ? FN_MIN : FN_MAX, fn_combine_nc(E, acc, y, line, col), line, col);
            fn_link(r, 0, acc);
            fn_link(r, 1, y);
            acc = r;
        }
        return fn_value(acc);
    }
    if (!strcmp(name, "clamp") || !strcmp(name, "lerp")) {
        fnode *x = fn_need(E, a[0], line, col, "the first argument"), *y = fn_need(E, a[1], line, col, "the second argument");
        fnode *z = fn_need(E, a[2], line, col, "the third argument");
        int nc = fn_combine_nc(E, x, y, line, col);
        if (name[0] == 'c') { /* clamp(x, lo, hi) */
            nc = fn_combine_nc(E, x, z, line, col) > nc ? fn_combine_nc(E, x, z, line, col) : nc;
            r = fn_new(E, FN_CLAMP, nc, line, col);
        } else { /* lerp(a, b, t) */
            if (z->nc != 1 && z->nc != nc) pl_eval_error(E, line, col, NULL, "lerp's t must be gray or match a and b");
            r = fn_new(E, FN_MIX, nc, line, col);
        }
        fn_link(r, 0, x);
        fn_link(r, 1, y);
        fn_link(r, 2, z);
        return fn_value(r);
    }
    pl_eval_error(E, line, col, NULL, "%s doesn't take fields", name);
}

value pl_field_member(pl_eval *E, value f, const char *name, int line, int col) {
    static const char comps[] = "rgbxyz";
    const char *p = name[0] && !name[1] ? strchr(comps, name[0]) : NULL;
    int c;
    fnode *n;
    if (!p) pl_eval_error(E, line, col, NULL, "a field's components are .r .g .b (or .x .y .z), not .%s", name);
    c = (int)(p - comps) % 3;
    if (c >= f.u.f->nc) pl_eval_error(E, line, col, NULL, "this field has %d component%s, so no .%s", f.u.f->nc, f.u.f->nc == 1 ? "" : "s", name);
    if (f.u.f->nc == 1) return f;
    n = fn_new(E, FN_COMP, 1, line, col);
    n->ip[0] = c;
    fn_link(n, 0, f.u.f);
    return fn_value(n);
}

/* ------------------------------------------------------------------ calls of material nodes */

typedef struct margs {
    pl_eval *E;
    const char *fname;
    int line, col;
    int npos, nnamed;
    value pos[16];
    const char *names[16];
    value named[16];
    int nline[16], ncol[16], pline[16], pcol[16];
    uint32_t used;     /* named arguments read */
    int posused;
    const struct expr *pexpr[16]; /* positional expressions (image paths must be literals) */
} margs;

/* argument `name`, or positional `pos` (-1: named only); has = 0 when absent */
static value marg(margs *A, const char *name, int pos, int *has, int *line, int *col) {
    int i;
    value none;
    memset(&none, 0, sizeof none);
    for (i = 0; i < A->nnamed; i++)
        if (!strcmp(A->names[i], name)) {
            A->used |= 1u << i;
            *has = 1;
            *line = A->nline[i];
            *col = A->ncol[i];
            return A->named[i];
        }
    if (pos >= 0 && pos < A->npos) {
        if (pos + 1 > A->posused) A->posused = pos + 1;
        *has = 1;
        *line = A->pline[pos];
        *col = A->pcol[pos];
        return A->pos[pos];
    }
    *has = 0;
    *line = A->line;
    *col = A->col;
    return none;
}

static double marg_num(margs *A, const char *name, int pos, double dflt, int required) {
    int has, line, col;
    value v = marg(A, name, pos, &has, &line, &col);
    if (!has) {
        if (required) pl_eval_error(A->E, A->line, A->col, "arguments", "%s needs '%s'", A->fname, name);
        return dflt;
    }
    if (v.k != V_NUM) pl_eval_error(A->E, line, col, NULL, "%s's '%s' must be a number, not a %s", A->fname, name, pl_vkind_name(v.k));
    return v.u.n;
}

static int marg_int(margs *A, const char *name, int pos, int dflt, int lo, int hi, int required) {
    double x = marg_num(A, name, pos, dflt, required);
    if (x != dm_floor(x) || x < lo || x > hi)
        pl_eval_error(A->E, A->line, A->col, "arguments", "%s's '%s' is a whole number, %d..%d", A->fname, name, lo, hi);
    return (int)x;
}

static double marg_pos(margs *A, const char *name, int pos, double dflt, int required) {
    double x = marg_num(A, name, pos, dflt, required);
    if (!(x > 0)) pl_eval_error(A->E, A->line, A->col, "arguments", "%s's '%s' must be greater than 0", A->fname, name);
    return x;
}

static fnode *marg_field(margs *A, const char *name, int pos, int required) {
    int has, line, col;
    value v = marg(A, name, pos, &has, &line, &col);
    if (!has) {
        if (required) pl_eval_error(A->E, A->line, A->col, "arguments", "%s needs '%s'", A->fname, name);
        return NULL;
    }
    return fn_need(A->E, v, line, col, name);
}

static fnode *marg_gray(margs *A, const char *name, int pos, int required) {
    fnode *f = marg_field(A, name, pos, required);
    if (f && f->nc != 1) pl_eval_error(A->E, A->line, A->col, NULL, "%s's '%s' must be a gray field", A->fname, name);
    return f;
}

static const char *marg_str(margs *A, const char *name, int pos, const char *dflt, const char *choices) {
    int has, line, col;
    value v = marg(A, name, pos, &has, &line, &col);
    const char *c;
    size_t n;
    if (!has) return dflt;
    if (v.k != V_STR) pl_eval_error(A->E, line, col, NULL, "%s's '%s' must be a string", A->fname, name);
    n = strlen(v.u.s);
    for (c = choices; *c;) { /* "a|b|c" */
        const char *bar = strchr(c, '|');
        size_t len = bar ? (size_t)(bar - c) : strlen(c);
        if (len == n && !strncmp(c, v.u.s, n)) return v.u.s;
        c += len + (bar ? 1 : 0);
    }
    pl_eval_error(A->E, line, col, NULL, "%s's '%s' is one of %s, not '%s'", A->fname, name, choices, v.u.s);
}

static void margs_done(margs *A) {
    int i;
    if (A->posused < A->npos)
        pl_eval_error(A->E, A->pline[A->posused], A->pcol[A->posused], "arguments", "%s takes %d positional argument%s", A->fname,
                      A->posused, A->posused == 1 ? "" : "s");
    for (i = 0; i < A->nnamed; i++)
        if (!(A->used & (1u << i))) pl_eval_error(A->E, A->nline[i], A->ncol[i], "unknown-option", "%s has no option '%s'", A->fname, A->names[i]);
}

static mbuild *MB(pl_eval *E) { return (mbuild *)E->mat; }

/* cells that fit a whole number of times: max(1, round(extent / size)), at most 65536 */
static int fit_cells(double extent, double size) {
    double r = dm_round(extent / size);
    return r < 1 ? 1 : r > 65536 ? 65536 : (int)r;
}

static void add_gen(pl_eval *E, fnode *n, int seed_ip) {
    matinst *in = MB(E)->in;
    (void)seed_ip;
    PL_RESERVE(fnode *, in->gens, in->capgen, in->ngen + 1);
    in->gens[in->ngen++] = n;
}

static value mat_record(pl_eval *E, const char *const *keys, fnode **vals, int n) {
    value v;
    int i;
    v.k = V_REC;
    v.u.r = PL_NEW(E->A, vrec, 1);
    v.u.r->n = n;
    v.u.r->keys = (const char **)PL_NEW(E->A, const char *, n + 1);
    v.u.r->vals = PL_NEW(E->A, value, n + 1);
    for (i = 0; i < n; i++) {
        v.u.r->keys[i] = keys[i];
        v.u.r->vals[i] = fn_value(vals[i]);
    }
    return v;
}

static value b_noise(margs *A, int op) {
    pl_eval *E = A->E;
    matinst *in = MB(E)->in;
    double size = marg_pos(A, "size", 0, 0, 1);
    fnode *n = fn_new(E, op, 1, A->line, A->col);
    n->ip[1] = fit_cells(in->W, size);
    n->ip[2] = fit_cells(in->H, size);
    n->ip[0] = marg_int(A, "seed", -1, 0, -2147483647, 2147483647, 0);
    if (op == FN_FBM) {
        n->ip[3] = marg_int(A, "octaves", -1, 5, 1, 12, 0);
        n->p[0] = marg_num(A, "gain", -1, 0.5, 0);
        if (!(n->p[0] > 0 && n->p[0] <= 1)) pl_eval_error(E, A->line, A->col, "arguments", "noise.fbm's gain is in 0 (exclusive) .. 1");
    }
    if (op == FN_CELLS) {
        static const char *const keys[] = {"distance", "edge", "id"};
        fnode *outs[3];
        int k;
        n->p[0] = marg_num(A, "jitter", -1, 1, 0);
        if (n->p[0] < 0 || n->p[0] > 1) pl_eval_error(E, A->line, A->col, "arguments", "noise.cells' jitter is 0..1");
        margs_done(A);
        add_gen(E, n, 0);
        for (k = 0; k < 3; k++) outs[k] = fn_clone(E, n, k);
        return mat_record(E, keys, outs, 3);
    }
    margs_done(A);
    add_gen(E, n, 0);
    return fn_value(n);
}

static value b_noise_value(margs *A) { return b_noise(A, FN_VALUE); }
static value b_noise_perlin(margs *A) { return b_noise(A, FN_PERLIN); }
static value b_noise_fbm(margs *A) { return b_noise(A, FN_FBM); }
static value b_noise_cells(margs *A) { return b_noise(A, FN_CELLS); }
static value b_noise_white(margs *A) { return b_noise(A, FN_WHITE); }

/* bricks, tiles and planks: one generator with six outputs */
static value bricks_record(margs *A, fnode *n) {
    static const char *const keys[] = {"height", "mortar", "edge", "id", "x", "y"};
    fnode *outs[6];
    int k;
    if (!(n->p[2] >= 0)) pl_eval_error(A->E, A->line, A->col, "arguments", "%s's gap can't be negative", A->fname);
    if (!(n->p[3] >= 0)) pl_eval_error(A->E, A->line, A->col, "arguments", "%s's bevel can't be negative", A->fname);
    margs_done(A);
    for (k = 0; k < 6; k++) outs[k] = fn_clone(A->E, n, k);
    return mat_record(A->E, keys, outs, 6);
}

static value b_pattern_bricks(margs *A) {
    fnode *n = fn_new(A->E, FN_BRICKS, 1, A->line, A->col);
    n->ip[1] = marg_int(A, "columns", -1, 0, 1, 65536, 1);
    n->ip[2] = marg_int(A, "rows", -1, 0, 1, 65536, 1);
    n->p[1] = marg_num(A, "offset", -1, 0.5, 0);
    n->p[2] = marg_num(A, "mortar", -1, 0.01, 0);
    n->p[3] = marg_num(A, "bevel", -1, 0, 0);
    return bricks_record(A, n);
}

static value b_pattern_tiles(margs *A) {
    fnode *n = fn_new(A->E, FN_BRICKS, 1, A->line, A->col);
    n->ip[1] = marg_int(A, "columns", -1, 0, 1, 65536, 1);
    n->ip[2] = marg_int(A, "rows", -1, 0, 1, 65536, 1);
    n->p[1] = 0;
    n->p[2] = marg_num(A, "gap", -1, 0.005, 0);
    n->p[3] = marg_num(A, "bevel", -1, 0, 0);
    return bricks_record(A, n);
}

static value b_pattern_planks(margs *A) {
    matinst *in = MB(A->E)->in;
    fnode *n = fn_new(A->E, FN_BRICKS, 1, A->line, A->col);
    n->ip[2] = marg_int(A, "rows", -1, 0, 1, 65536, 1);
    n->ip[1] = fit_cells(in->W, marg_pos(A, "length", -1, 0, 1));
    n->ip[3] = 1; /* joints shifted by a random amount per row */
    n->ip[0] = marg_int(A, "seed", -1, 0, -2147483647, 2147483647, 0);
    n->p[2] = marg_num(A, "gap", -1, 0.003, 0);
    n->p[3] = marg_num(A, "bevel", -1, 0, 0);
    return bricks_record(A, n);
}

static value b_pattern_gradient(margs *A) {
    fnode *n = fn_new(A->E, FN_PGRADIENT, 1, A->line, A->col);
    n->ip[0] = marg_str(A, "axis", 0, "x", "x|y")[0] == 'y';
    n->ip[1] = marg_str(A, "profile", -1, "ramp", "ramp|triangle")[0] == 't';
    margs_done(A);
    return fn_value(n);
}

static value b_levels(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *n = fn_new(A->E, FN_LEVELS, f->nc, A->line, A->col);
    n->p[0] = marg_num(A, "lo", -1, 0, 0);
    n->p[1] = marg_num(A, "hi", -1, 1, 0);
    n->p[2] = marg_num(A, "gamma", -1, 1, 0);
    n->p[3] = marg_num(A, "outLo", -1, 0, 0);
    n->p[4] = marg_num(A, "outHi", -1, 1, 0);
    if (!(n->p[1] > n->p[0])) pl_eval_error(A->E, A->line, A->col, "arguments", "levels: hi must be greater than lo");
    if (!(n->p[2] > 0)) pl_eval_error(A->E, A->line, A->col, "arguments", "levels: gamma must be greater than 0");
    margs_done(A);
    fn_link(n, 0, f);
    return fn_value(n);
}

/* a list of numbers or of numeric lists of `nc` */
static double *mat_table(margs *A, value v, int line, int col, int nc, int *count, const char *what) {
    double *t;
    int i, k;
    if (v.k != V_LIST || v.u.l->n < 2) pl_eval_error(A->E, line, col, NULL, "%s is a list of at least two items", what);
    t = PL_NEW(A->E->A, double, v.u.l->n * nc + 1);
    for (i = 0; i < v.u.l->n; i++) {
        value it = v.u.l->items[i];
        if (it.k != V_LIST || it.u.l->n != nc) pl_eval_error(A->E, line, col, NULL, "each item of %s has %d numbers", what, nc);
        for (k = 0; k < nc; k++) {
            if (it.u.l->items[k].k != V_NUM) pl_eval_error(A->E, line, col, NULL, "%s holds numbers", what);
            t[i * nc + k] = it.u.l->items[k].u.n;
        }
    }
    *count = v.u.l->n;
    return t;
}

static value b_curve(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *n;
    int has, line, col, cnt, i;
    value pts = marg(A, "points", 1, &has, &line, &col);
    double *t;
    if (!has) pl_eval_error(A->E, A->line, A->col, "arguments", "curve needs 'points'");
    t = mat_table(A, pts, line, col, 2, &cnt, "curve's points");
    for (i = 1; i < cnt; i++)
        if (!(t[2 * i] > t[2 * i - 2])) pl_eval_error(A->E, line, col, "arguments", "curve's points must be in increasing x");
    margs_done(A);
    n = fn_new(A->E, FN_CURVE, f->nc, A->line, A->col);
    n->table = t;
    n->ntable = cnt;
    fn_link(n, 0, f);
    return fn_value(n);
}

static value b_gradient(margs *A) {
    fnode *f = marg_gray(A, "f", 0, 1), *n;
    int has, line, col, cnt;
    value cols = marg(A, "colors", 1, &has, &line, &col);
    if (!has) pl_eval_error(A->E, A->line, A->col, "arguments", "gradient needs 'colors'");
    n = fn_new(A->E, FN_GRADIENT, 3, A->line, A->col);
    n->table = mat_table(A, cols, line, col, 3, &cnt, "gradient's colors");
    n->ntable = cnt;
    margs_done(A);
    fn_link(n, 0, f);
    return fn_value(n);
}

static value b_invert(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *n = fn_new(A->E, FN_SUB, f->nc, A->line, A->col);
    double one = 1;
    margs_done(A);
    fn_link(n, 0, fn_const(A->E, &one, 1, A->line, A->col));
    fn_link(n, 1, f);
    return fn_value(n);
}

static value b_mix(margs *A) {
    fnode *a = marg_field(A, "a", 0, 1), *b = marg_field(A, "b", 1, 1), *t = marg_field(A, "t", 2, 1), *n;
    int nc = fn_combine_nc(A->E, a, b, A->line, A->col);
    if (t->nc != 1 && t->nc != nc) pl_eval_error(A->E, A->line, A->col, NULL, "mix's t must be gray or match a and b");
    margs_done(A);
    n = fn_new(A->E, FN_MIX, nc, A->line, A->col);
    fn_link(n, 0, a);
    fn_link(n, 1, b);
    fn_link(n, 2, t);
    return fn_value(n);
}

static value b_blend(margs *A) {
    static const char *const modes = "multiply|screen|overlay|add|subtract|lighten|darken|difference";
    fnode *a = marg_field(A, "a", 0, 1), *b = marg_field(A, "b", 1, 1), *op = marg_field(A, "opacity", -1, 0), *n;
    const char *mode = marg_str(A, "mode", -1, "multiply", modes);
    double one = 1;
    int nc = fn_combine_nc(A->E, a, b, A->line, A->col);
    margs_done(A);
    n = fn_new(A->E, FN_BLEND, nc, A->line, A->col);
    n->ip[0] = !strcmp(mode, "multiply") ? BM_MULTIPLY : !strcmp(mode, "screen") ? BM_SCREEN : !strcmp(mode, "overlay") ? BM_OVERLAY
             : !strcmp(mode, "add") ? BM_ADD : !strcmp(mode, "subtract") ? BM_SUBTRACT : !strcmp(mode, "lighten") ? BM_LIGHTEN
             : !strcmp(mode, "darken") ? BM_DARKEN : BM_DIFFERENCE;
    if (!op) op = fn_const(A->E, &one, 1, A->line, A->col);
    if (op->nc != 1) pl_eval_error(A->E, A->line, A->col, NULL, "blend's opacity must be gray");
    fn_link(n, 0, a);
    fn_link(n, 1, b);
    fn_link(n, 2, op);
    return fn_value(n);
}

static value b_random(margs *A) {
    fnode *id = marg_gray(A, "id", 0, 1), *n = fn_new(A->E, FN_RANDOM, 1, A->line, A->col);
    n->ip[0] = marg_int(A, "seed", -1, 0, -2147483647, 2147483647, 0);
    margs_done(A);
    fn_link(n, 0, id);
    return fn_value(n);
}

static value b_warp(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *dx = marg_gray(A, "dx", -1, 0), *dy = marg_gray(A, "dy", -1, 0), *n;
    double half = 0.5;
    n = fn_new(A->E, FN_WARP, f->nc, A->line, A->col);
    n->p[0] = marg_num(A, "amount", -1, 0, 1);
    margs_done(A);
    fn_link(n, 0, f);
    fn_link(n, 1, dx ? dx : fn_const(A->E, &half, 1, A->line, A->col));
    fn_link(n, 2, dy ? dy : fn_const(A->E, &half, 1, A->line, A->col));
    return fn_value(n);
}

static value b_transform(margs *A) {
    matinst *in = MB(A->E)->in;
    fnode *f = marg_field(A, "f", 0, 1), *n = fn_new(A->E, FN_TRANSFORM, f->nc, A->line, A->col);
    int has, line, col;
    value off = marg(A, "offset", -1, &has, &line, &col);
    int rot = marg_int(A, "rotate", -1, 0, 0, 270, 0);
    n->ip[1] = marg_int(A, "scale", -1, 1, 1, 4096, 0);
    if (rot % 90) pl_eval_error(A->E, A->line, A->col, "arguments", "transform rotates by 0, 90, 180 or 270 degrees, which keep the tile repeating");
    if ((rot == 90 || rot == 270) && in->W != in->H)
        pl_eval_error(A->E, A->line, A->col, "arguments", "transform rotates by 90 or 270 degrees only on a square tile");
    n->ip[0] = rot / 90;
    if (has) {
        if (off.k != V_LIST || off.u.l->n != 2 || off.u.l->items[0].k != V_NUM || off.u.l->items[1].k != V_NUM)
            pl_eval_error(A->E, line, col, NULL, "transform's offset is [x, y] in meters");
        n->p[0] = off.u.l->items[0].u.n;
        n->p[1] = off.u.l->items[1].u.n;
    }
    margs_done(A);
    fn_link(n, 0, f);
    return fn_value(n);
}

static value b_tile(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *n = fn_new(A->E, FN_TILE, f->nc, A->line, A->col);
    int has, line, col, k;
    value c = marg(A, "n", 1, &has, &line, &col);
    double rep[2] = {0, 0};
    if (!has) pl_eval_error(A->E, A->line, A->col, "arguments", "tile needs 'n', the repeats (a number or [nx, ny])");
    if (c.k == V_NUM) rep[0] = rep[1] = c.u.n;
    else if (c.k == V_LIST && c.u.l->n == 2 && c.u.l->items[0].k == V_NUM && c.u.l->items[1].k == V_NUM) {
        rep[0] = c.u.l->items[0].u.n;
        rep[1] = c.u.l->items[1].u.n;
    }
    for (k = 0; k < 2; k++) {
        if (!(rep[k] >= 1 && rep[k] <= 4096 && rep[k] == dm_floor(rep[k]))) break;
        n->ip[k] = (int)rep[k];
    }
    if (k < 2)
        pl_eval_error(A->E, line, col, "arguments", "tile repeats a whole number of times, 1..4096, to keep the tile repeating");
    margs_done(A);
    fn_link(n, 0, f);
    return fn_value(n);
}

static value b_sample(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *x = marg_gray(A, "x", 1, 1), *y = marg_gray(A, "y", 2, 1), *n;
    margs_done(A);
    n = fn_new(A->E, FN_SAMPLE, f->nc, A->line, A->col);
    fn_link(n, 0, f);
    fn_link(n, 1, x);
    fn_link(n, 2, y);
    return fn_value(n);
}

static value b_blur(margs *A) {
    fnode *f = marg_field(A, "f", 0, 1), *bx, *by;
    double r = marg_pos(A, "radius", 1, 0, 1);
    margs_done(A);
    bx = fn_new(A->E, FN_BLURX, f->nc, A->line, A->col);
    bx->p[0] = r;
    bx->raster = 1;
    fn_link(bx, 0, f);
    by = fn_new(A->E, FN_BLURY, f->nc, A->line, A->col);
    by->p[0] = r;
    by->raster = 1;
    fn_link(by, 0, bx);
    return fn_value(by);
}

static fnode *normal_of(pl_eval *E, fnode *h, double strength, int line, int col) {
    fnode *n = fn_new(E, FN_NORMAL, 3, line, col);
    n->p[0] = strength;
    n->raster = 1;
    fn_link(n, 0, h);
    return n;
}

static value b_normal_from_height(margs *A) {
    fnode *h = marg_gray(A, "height", 0, 1);
    double s = marg_num(A, "strength", -1, 1, 0);
    margs_done(A);
    return fn_value(normal_of(A->E, h, s, A->line, A->col));
}

static value b_ao_from_height(margs *A) {
    fnode *h = marg_gray(A, "height", 0, 1), *n = fn_new(A->E, FN_AO, 1, A->line, A->col);
    n->p[0] = marg_pos(A, "radius", -1, 0.02, 0);
    margs_done(A);
    n->raster = 1;
    fn_link(n, 0, h);
    return fn_value(n);
}

static value b_image(margs *A) {
    matinst *in = MB(A->E)->in;
    int has, line, col;
    value path = marg(A, "path", 0, &has, &line, &col);
    const char *why;
    fnode *n;
    if (!has || path.k != V_STR || !A->pexpr[0] || A->pexpr[0]->k != E_STR)
        pl_eval_error(A->E, line, col, "path", "image's path must be written as a string literal, so the files a material uses are known from its text");
    if ((why = pl_path_problem(path.u.s)) != NULL) pl_eval_error(A->E, line, col, "path", "the path '%s' %s", path.u.s, why);
    n = fn_new(A->E, FN_IMAGE, 3, A->line, A->col);
    n->str = path.u.s;
    n->ip[0] = marg_str(A, "space", -1, "srgb", "srgb|linear")[0] == 'l';
    margs_done(A);
    n->raster = 1;
    PL_RESERVE(plob_reference, in->refs, in->caprefs, in->nrefs + 1);
    in->refs[in->nrefs].kind = PLOB_REF_IMAGE;
    in->refs[in->nrefs].path = path.u.s;
    in->refs[in->nrefs].line = line;
    in->refs[in->nrefs].step = 0;
    in->nrefs++;
    return fn_value(n);
}

static value b_pack(margs *A, int nc) {
    static const char *const names[] = {"r", "g", "b"};
    static const char *const vnames[] = {"x", "y"};
    fnode *n = fn_new(A->E, FN_PACK, nc, A->line, A->col);
    int k;
    for (k = 0; k < nc; k++) fn_link(n, k, marg_gray(A, nc == 3 ? names[k] : vnames[k], k, 1));
    margs_done(A);
    return fn_value(n);
}

static value b_color(margs *A) { return b_pack(A, 3); }
static value b_vector(margs *A) { return b_pack(A, 2); }

/* rgb('#9b4a36'): an sRGB hex color as a linear 3-list (a value, not a field) */
static value b_rgb(margs *A) {
    int has, line, col, k;
    value s = marg(A, "hex", 0, &has, &line, &col), out;
    const char *h;
    if (!has || s.k != V_STR) pl_eval_error(A->E, line, col, NULL, "rgb takes a hex color string, e.g. rgb('#9b4a36')");
    h = s.u.s[0] == '#' ? s.u.s + 1 : s.u.s;
    if (strlen(h) != 6) pl_eval_error(A->E, line, col, NULL, "rgb takes six hex digits, e.g. '#9b4a36'");
    margs_done(A);
    out.k = V_LIST;
    out.u.l = PL_NEW(A->E->A, vlist, 1);
    out.u.l->n = 3;
    out.u.l->items = PL_NEW(A->E->A, value, 3);
    for (k = 0; k < 3; k++) {
        int d[2], j;
        double x;
        for (j = 0; j < 2; j++) {
            char c = h[2 * k + j];
            d[j] = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d[j] < 0) pl_eval_error(A->E, line, col, NULL, "'%s' isn't a hex color", s.u.s);
        }
        x = (d[0] * 16 + d[1]) / 255.0;
        out.u.l->items[k].k = V_NUM;
        out.u.l->items[k].u.n = x <= 0.04045 ? x / 12.92 : dm_pow((x + 0.055) / 1.055, 2.4);
    }
    return out;
}

typedef value (*mbuilder)(margs *A);
static const struct {
    const char *name;
    mbuilder fn;
} NODES[] = {
    {"noise.value", b_noise_value},
    {"noise.perlin", b_noise_perlin},
    {"noise.fbm", b_noise_fbm},
    {"noise.cells", b_noise_cells},
    {"noise.white", b_noise_white},
    {"pattern.bricks", b_pattern_bricks},
    {"pattern.tiles", b_pattern_tiles},
    {"pattern.planks", b_pattern_planks},
    {"pattern.gradient", b_pattern_gradient},
    {"levels", b_levels},
    {"curve", b_curve},
    {"gradient", b_gradient},
    {"invert", b_invert},
    {"mix", b_mix},
    {"blend", b_blend},
    {"random", b_random},
    {"warp", b_warp},
    {"transform", b_transform},
    {"tile", b_tile},
    {"sample", b_sample},
    {"blur", b_blur},
    {"normal.fromHeight", b_normal_from_height},
    {"ao.fromHeight", b_ao_from_height},
    {"image", b_image},
    {"color", b_color},
    {"vector", b_vector},
    {"rgb", b_rgb},
    {NULL, NULL},
};

static int mat_scope_has(const env *scope, const char *name) {
    const env *s;
    int i;
    for (s = scope; s; s = s->parent)
        for (i = 0; i < s->n; i++)
            if (!strcmp(s->names[i], name)) return 1;
    return 0;
}

int pl_mat_name(pl_eval *E, const char *name, value *out) {
    if (!strcmp(name, "pos")) {
        static const char *const keys[] = {"x", "y"};
        fnode *xy[2];
        xy[0] = fn_new(E, FN_POSX, 1, 0, 0);
        xy[1] = fn_new(E, FN_POSY, 1, 0, 0);
        *out = mat_record(E, keys, xy, 2);
        return 1;
    }
    return 0;
}

int pl_mat_call(pl_eval *E, const struct expr *e, struct env *scope, value *out) {
    char name[64];
    const expr *c = e->a;
    margs A;
    int k, i;
    if (c->k == E_NAME) {
        if (mat_scope_has(scope, c->str)) return 0;
        snprintf(name, sizeof name, "%s", c->str);
    } else if (c->k == E_MEMBER && c->a->k == E_NAME && !mat_scope_has(scope, c->a->str)) {
        snprintf(name, sizeof name, "%s.%s", c->a->str, c->str);
    } else return 0;
    for (k = 0; NODES[k].name; k++)
        if (!strcmp(NODES[k].name, name)) break;
    if (!NODES[k].name) {
        if (c->k == E_MEMBER) /* a namespace we know, a name we don't */
            for (i = 0; NODES[i].name; i++)
                if (!strncmp(NODES[i].name, c->a->str, strlen(c->a->str)) && NODES[i].name[strlen(c->a->str)] == '.')
                    pl_eval_error(E, e->line, e->col, "unknown-name", "there is no node '%s'", name);
        return 0;
    }
    memset(&A, 0, sizeof A);
    A.E = E;
    A.fname = NODES[k].name;
    A.line = e->line;
    A.col = e->col;
    if (e->n > 16) pl_eval_error(E, e->line, e->col, "arguments", "too many arguments");
    for (i = 0; i < e->n; i++) {
        value v = pl_eval_expr(E, e->items[i], scope);
        if (e->keys && e->keys[i]) {
            A.names[A.nnamed] = e->keys[i];
            A.named[A.nnamed] = v;
            A.nline[A.nnamed] = e->items[i]->line;
            A.ncol[A.nnamed] = e->items[i]->col;
            A.nnamed++;
        } else {
            A.pexpr[A.npos] = e->items[i];
            A.pline[A.npos] = e->items[i]->line;
            A.pcol[A.npos] = e->items[i]->col;
            A.pos[A.npos++] = v;
        }
    }
    *out = NODES[k].fn(&A);
    return 1;
}

/* ------------------------------------------------------------------ instantiating a material */

static const char *const CH_NAMES[PLOB_CH_COUNT] = {"baseColor", "normal", "height", "roughness", "metallic", "ao", "emission",
                                                    "opacity", "clearcoat", "clearcoatRoughness", "anisotropy",
                                                    "anisotropyDirection"};
static const int CH_NC[PLOB_CH_COUNT] = {3, 3, 1, 1, 1, 1, 3, 1, 1, 1, 1, 2};

const char *plob_channel_name(int ch) { return ch >= 0 && ch < PLOB_CH_COUNT ? CH_NAMES[ch] : ch == PLOB_CH_NODE ? "node" : "?"; }
int plob_channel_components(int ch) { return ch >= 0 && ch < PLOB_CH_COUNT ? CH_NC[ch] : 0; }

static void mdiag(plob_mat *m, int sev, const char *code, int line, int col, const char *fmt, ...) PL_PRINTF(6, 7);
static void mdiag(plob_mat *m, int sev, const char *code, int line, int col, const char *fmt, ...) {
    char buf[1200];
    va_list ap;
    plob_diag *d;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    PL_RESERVE(plob_diag, m->diags, m->capdiags, m->ndiags + 1);
    d = &m->diags[m->ndiags++];
    memset(d, 0, sizeof *d);
    d->severity = (plob_severity)sev;
    d->code = pl_strndup(&m->inst->A, code, strlen(code));
    d->message = pl_strndup(&m->inst->A, buf, strlen(buf));
    d->line = line;
    d->col = col;
    d->file = m->p->filename;
    if (sev == PLOB_ERROR) m->nerrors++;
}

static void bind_global(matinst *in, env *g, const char *name, value v) {
    const char **nn = PL_NEW(&in->A, const char *, g->n + 1);
    value *nv = PL_NEW(&in->A, value, g->n + 1);
    if (g->n) {
        memcpy((void *)nn, g->names, sizeof(char *) * (size_t)g->n);
        memcpy(nv, g->vals, sizeof(value) * (size_t)g->n);
    }
    nn[g->n] = name;
    nv[g->n] = v;
    g->names = nn;
    g->vals = nv;
    g->n++;
}

static int eval_in(pl_eval *E, plob_mat *m, const expr *e, env *scope, value *out) {
    if (pl_eval_guarded(E, e, scope, out)) return 1;
    mdiag(m, PLOB_ERROR, E->err_code ? E->err_code : "type", E->err_line, E->err_col, "%s", E->err);
    return 0;
}

static mparam *find_param(plob_mat *m, const char *name) {
    int i;
    for (i = 0; i < m->nparams; i++)
        if (!strcmp(m->params[i].name, name)) return &m->params[i];
    return NULL;
}

static value param_value(matinst *in, const mparam *mp) {
    value v;
    int k;
    if (mp->is_switch) {
        v.k = V_BOOL;
        v.u.b = mp->value[0] != 0;
    } else if (mp->ncomp == 1) {
        v.k = V_NUM;
        v.u.n = mp->value[0];
    } else {
        v.k = V_LIST;
        v.u.l = PL_NEW(&in->A, vlist, 1);
        v.u.l->n = 3;
        v.u.l->items = PL_NEW(&in->A, value, 3);
        for (k = 0; k < 3; k++) {
            v.u.l->items[k].k = V_NUM;
            v.u.l->items[k].u.n = mp->value[k];
        }
    }
    return v;
}

/* `graph name, tile:, texel:, height:` */
static void read_header(pl_eval *E, plob_mat *m, const stmt *s) {
    matinst *in = m->inst;
    int i;
    value v;
    for (i = 0; i < s->nargs; i++) {
        const arg *a = &s->args[i];
        if (!eval_in(E, m, a->e, NULL, &v)) continue;
        if (!a->name) {
            if (i != 0 || v.k != V_STR) mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "graph's first argument is the material's name, a string");
            else in->name = v.u.s;
        } else if (!strcmp(a->name, "tile")) {
            if (v.k == V_NUM) in->W = in->H = v.u.n;
            else if (v.k == V_LIST && v.u.l->n == 2 && v.u.l->items[0].k == V_NUM && v.u.l->items[1].k == V_NUM) {
                in->W = v.u.l->items[0].u.n;
                in->H = v.u.l->items[1].u.n;
            } else in->W = 0;
            if (!(in->W > 0 && in->H > 0)) {
                mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "graph's tile is its size in meters, a number or [width, height], greater than 0");
                in->W = in->H = 1;
            }
        } else if (!strcmp(a->name, "texel")) {
            if (v.k != V_NUM || !(v.u.n > 0)) mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "graph's texel is a size in meters, greater than 0");
            else in->texel = v.u.n;
        } else if (!strcmp(a->name, "height")) {
            if (v.k != V_LIST || v.u.l->n != 2 || v.u.l->items[0].k != V_NUM || v.u.l->items[1].k != V_NUM ||
                !(v.u.l->items[1].u.n > v.u.l->items[0].u.n))
                mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "graph's height is the range [lo, hi] in meters the height channel is written over");
            else {
                in->hlo = v.u.l->items[0].u.n;
                in->hhi = v.u.l->items[1].u.n;
            }
        } else mdiag(m, PLOB_ERROR, "unknown-option", a->line, a->col, "graph has no option '%s' (options: tile, texel, height)", a->name);
    }
    if (!in->name) mdiag(m, PLOB_ERROR, "arguments", s->line, s->col, "graph needs a name: `graph 'red_brick', tile: [2, 1.2]`");
}

static void read_param(pl_eval *E, plob_mat *m, const stmt *s, env *g) {
    matinst *in = m->inst;
    mparam *mp = find_param(m, s->name);
    value v;
    int i, first = mp == NULL;
    if (first) {
        PL_RESERVE(mparam, m->params, m->capparams, m->nparams + 1);
        mp = &m->params[m->nparams++];
        memset(mp, 0, sizeof *mp);
        mp->name = pl_strndup(&m->p->arena, s->name, strlen(s->name));
    }
    if (first || !mp->overridden) {
        if (!eval_in(E, m, s->init, NULL, &v)) return;
        mp->is_switch = v.k == V_BOOL;
        if (v.k == V_NUM || v.k == V_BOOL) {
            mp->ncomp = 1;
            mp->value[0] = v.k == V_NUM ? v.u.n : v.u.b;
        } else if (v.k == V_LIST && v.u.l->n == 3 && v.u.l->items[0].k == V_NUM && v.u.l->items[1].k == V_NUM && v.u.l->items[2].k == V_NUM) {
            mp->ncomp = 3;
            for (i = 0; i < 3; i++) mp->value[i] = v.u.l->items[i].u.n;
        } else {
            mdiag(m, PLOB_ERROR, "type", s->line, s->col, "a param is a number, true/false or a color [r, g, b], not a %s", pl_vkind_name(v.k));
            return;
        }
    }
    for (i = 0; i < s->nargs; i++) {
        const arg *a = &s->args[i];
        if (!a->name || strcmp(a->name, "range") != 0) {
            mdiag(m, PLOB_ERROR, "unknown-option", a->line, a->col, "param has one option, range: [lo, hi]");
            continue;
        }
        if (!eval_in(E, m, a->e, NULL, &v)) continue;
        if (v.k != V_LIST || v.u.l->n != 2 || v.u.l->items[0].k != V_NUM || v.u.l->items[1].k != V_NUM ||
            !(v.u.l->items[1].u.n > v.u.l->items[0].u.n) || mp->ncomp != 1 || mp->is_switch)
            mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "a number param's range is [lo, hi] with hi > lo");
        else {
            mp->has_range = 1;
            mp->range[0] = v.u.l->items[0].u.n;
            mp->range[1] = v.u.l->items[1].u.n;
        }
    }
    if (!mat_scope_has(g, mp->name)) bind_global(in, g, mp->name, param_value(in, mp));
    else mdiag(m, PLOB_ERROR, "redefined", s->line, s->col, "'%s' is already defined", mp->name);
}

static void read_output(pl_eval *E, plob_mat *m, const stmt *s, env *g) {
    matinst *in = m->inst;
    int i, ch;
    value v;
    for (i = 0; i < s->nargs; i++) {
        const arg *a = &s->args[i];
        fnode *f;
        if (!a->name) {
            mdiag(m, PLOB_ERROR, "arguments", a->line, a->col, "output names its channels: `output baseColor: c, roughness: r`");
            continue;
        }
        for (ch = 0; ch < PLOB_CH_COUNT; ch++)
            if (!strcmp(CH_NAMES[ch], a->name)) break;
        if (ch == PLOB_CH_COUNT) {
            mdiag(m, PLOB_ERROR, "unknown-option", a->line, a->col,
                  "there is no channel '%s' (baseColor, normal, height, roughness, metallic, ao, emission, opacity, clearcoat, "
                  "clearcoatRoughness, anisotropy, anisotropyDirection)", a->name);
            continue;
        }
        if (!eval_in(E, m, a->e, g, &v)) continue;
        f = fn_of(E, v, a->line, a->col);
        if (!f) {
            mdiag(m, PLOB_ERROR, "type", a->line, a->col, "the %s channel must be a field, a number or a color, not a %s", a->name, pl_vkind_name(v.k));
            continue;
        }
        if (f->nc != CH_NC[ch] && !(f->nc == 1 && (ch == PLOB_CH_BASECOLOR || ch == PLOB_CH_EMISSION))) {
            mdiag(m, PLOB_ERROR, "type", a->line, a->col, "the %s channel has %d component%s, not %d", a->name, CH_NC[ch], CH_NC[ch] == 1 ? "" : "s", f->nc);
            continue;
        }
        in->out[ch] = f;
        in->given[ch] = 1;
    }
}


static const char *gen_name(int op) {
    switch (op) {
    case FN_VALUE: return "noise.value";
    case FN_PERLIN: return "noise.perlin";
    case FN_FBM: return "noise.fbm";
    case FN_CELLS: return "noise.cells";
    default: return "noise.white";
    }
}

/* a field a tool can evaluate by itself (plob_mat_begin_node) */
static void add_node_name(matinst *in, const char *name, fnode *f) {
    PL_RESERVE(const char *, in->let_names, in->caplets, in->nlets + 1);
    in->let_nodes = (fnode **)pl_realloc(in->let_nodes, sizeof(fnode *) * (size_t)in->caplets);
    in->let_names[in->nlets] = name;
    in->let_nodes[in->nlets] = f;
    in->nlets++;
}

/* Evaluate the statements into a graph, with the current parameter values. */
static void instantiate(plob_mat *m) {
    program *p = m->p;
    matinst *in;
    pl_eval E;
    mbuild mb;
    char errbuf[1024];
    env *g;
    int i, k, seen_graph = 0, seen_output = 0;
    static const double defaults[PLOB_CH_COUNT][3] = {{0.8, 0.8, 0.8}, {0, 0, 1}, {0, 0, 0}, {0.5, 0, 0}, {0, 0, 0}, {1, 0, 0},
                                                      {0, 0, 0}, {1, 0, 0}, {0, 0, 0}, {0, 0, 0}, {0, 0, 0}, {1, 0, 0}};
    if (m->inst) {
        pl_arena_free(&m->inst->A);
        pl_free(m->inst->let_names);
        pl_free(m->inst->let_nodes);
        pl_free(m->inst->refs);
        pl_free(m->inst->gens);
        pl_free(m->inst);
    }
    in = (matinst *)pl_realloc(NULL, sizeof(matinst));
    memset(in, 0, sizeof *in);
    m->inst = in;
    in->W = in->H = 1;
    in->texel = 0;
    in->hlo = 0;
    in->hhi = 0.02;
    /* the diagnostics: loading's, then this instantiation's */
    m->ndiags = 0;
    m->nerrors = 0;
    for (i = 0; i < p->ndiags; i++) {
        PL_RESERVE(plob_diag, m->diags, m->capdiags, m->ndiags + 1);
        m->diags[m->ndiags++] = p->diags[i];
        if (p->diags[i].severity == PLOB_ERROR) m->nerrors++;
    }
    memset(&E, 0, sizeof E);
    E.A = &in->A;
    E.err = errbuf;
    mb.m = m;
    mb.in = in;
    E.mat = &mb;
    g = PL_NEW(&in->A, env, 1);
    for (i = 0; i < p->nstmts; i++) {
        const stmt *s = p->stmts[i];
        if (!seen_graph && !(s->k == S_MAT && !strcmp(s->name, "graph"))) {
            if (p->ok) mdiag(m, PLOB_ERROR, "syntax", s->line, s->col, "a material file starts with `graph 'name', tile: [width, height]`");
            return;
        }
        switch (s->k) {
        case S_MAT:
            if (!strcmp(s->name, "graph")) {
                if (seen_graph) mdiag(m, PLOB_ERROR, "redefined", s->line, s->col, "a material file has one `graph` line");
                else read_header(&E, m, s);
                seen_graph = 1;
                if (!(in->texel > 0)) in->texel = (in->W > in->H ? in->W : in->H) / 1024;
            } else {
                if (seen_output) mdiag(m, PLOB_ERROR, "redefined", s->line, s->col, "a material file has one `output` line");
                else read_output(&E, m, s, g);
                seen_output = 1;
            }
            break;
        case S_PARAM: read_param(&E, m, s, g); break;
        case S_LET: {
            value v;
            env *scope;
            if (mat_scope_has(g, s->name)) {
                mdiag(m, PLOB_ERROR, "redefined", s->line, s->col, "'%s' is already defined (names are constants)", s->name);
                break;
            }
            scope = PL_NEW(&in->A, env, 1); /* a let sees only the names above it */
            scope->n = g->n;
            scope->names = g->names;
            scope->vals = g->vals;
            if (!eval_in(&E, m, s->init, scope, &v)) v.k = V_NONE;
            bind_global(in, g, s->name, v);
            if (v.k == V_FIELD) add_node_name(in, s->name, v.u.f);
            else if (v.k == V_REC) /* a generator's outputs: `b.height` */
                for (k = 0; k < v.u.r->n; k++)
                    if (v.u.r->vals[k].k == V_FIELD) {
                        add_node_name(in, pl_sprintf(&in->A, "%s.%s", s->name, v.u.r->keys[k]), v.u.r->vals[k].u.f);
                    }
            break;
        }
        default: mdiag(m, PLOB_ERROR, "syntax", s->line, s->col, "unexpected statement"); break;
        }
    }
    if (!seen_graph) {
        if (p->ok) mdiag(m, PLOB_ERROR, "syntax", 1, 1, "a material file starts with `graph 'name', tile: [width, height]`");
        return;
    }
    if (!seen_output && p->ok) /* (a line that didn't parse may have been the output) */
        mdiag(m, PLOB_ERROR, "syntax", p->nstmts ? p->stmts[p->nstmts - 1]->line : 1, 1, "a material file ends with `output baseColor: ..., ...`");
    /* channels not given: their defaults; the normal from the height when there is one */
    for (k = 0; k < PLOB_CH_COUNT; k++) {
        if (in->out[k]) continue;
        if (k == PLOB_CH_NORMAL && in->out[PLOB_CH_HEIGHT]) in->out[k] = normal_of(&E, in->out[PLOB_CH_HEIGHT], 1, 0, 0);
        else in->out[k] = fn_const(&E, defaults[k], CH_NC[k], 0, 0);
    }
    /* generators of one kind sharing a seed make the same pattern */
    for (i = 0; i < in->ngen; i++)
        for (k = 0; k < i; k++)
            if (in->gens[i]->op == in->gens[k]->op && in->gens[i]->ip[0] == in->gens[k]->ip[0]) {
                mdiag(m, PLOB_WARNING, "seed", in->gens[i]->line, in->gens[i]->col,
                      "this %s has the same seed (%d) as the one on line %d: they make correlated patterns; give each its own seed",
                      gen_name(in->gens[i]->op), in->gens[i]->ip[0], in->gens[k]->line);
                break;
            }
}

/* ------------------------------------------------------------------ evaluation */

static uint32_t mhash(uint32_t a, uint32_t b, uint32_t c) {
    uint32_t h = a * 0x8da6b343u ^ b * 0xd8163841u ^ c * 0xcb1ab31fu;
    h ^= h >> 16;
    h *= 0x7feb352du;
    h ^= h >> 15;
    h *= 0x846ca68bu;
    h ^= h >> 16;
    return h;
}

static double unit32(uint32_t h) { return h / 4294967296.0; }

static long wrapl(long i, long n) {
    long r = i % n;
    return r < 0 ? r + n : r;
}

/* The binary32 rounding of every field value; a value not finite in binary32 becomes 0. */
static float r32(double v) {
    float f = (float)v;
    return (f == f && f - f == 0.0f) ? f : 0.0f;
}

static double fade5(double t) { return t * t * t * (t * (t * 6 - 15) + 10); }

/* A lattice coordinate reduced to one period (exactly: fmod is exact, so the fraction and the
 * wrapped cell don't change), so the cell index fits an integer wherever the point is. */
static double mat_lattice(double X, long n, long *cell) {
    double x0;
    X = dm_fmod(X, (double)n);
    x0 = dm_floor(X);
    *cell = (long)x0;
    return X - x0;
}

/* a coordinate wrapped into the tile, 0 .. extent */
static double mat_wrap_tile(double x, double extent) {
    x = dm_fmod(x, extent);
    return x < 0 ? x + extent : x;
}

static double perlin_raw(double tu, double tv, long nx, long ny, uint32_t seed) {
    static const double GX[8] = {1, -1, 0, 0, 0.70710678118654752, -0.70710678118654752, 0.70710678118654752, -0.70710678118654752};
    static const double GY[8] = {0, 0, 1, -1, 0.70710678118654752, 0.70710678118654752, -0.70710678118654752, -0.70710678118654752};
    long ix, iy;
    double fx = mat_lattice(tu * (double)nx, nx, &ix), fy = mat_lattice(tv * (double)ny, ny, &iy), g[4], sx, sy, top, bot;
    int k;
    for (k = 0; k < 4; k++) {
        long cx = ix + (k & 1), cy = iy + (k >> 1);
        uint32_t h = mhash((uint32_t)wrapl(cx, nx), (uint32_t)wrapl(cy, ny), seed) & 7;
        g[k] = GX[h] * (fx - (k & 1)) + GY[h] * (fy - (k >> 1));
    }
    sx = fade5(fx);
    sy = fade5(fy);
    top = g[0] + (g[1] - g[0]) * sx;
    bot = g[2] + (g[3] - g[2]) * sx;
    return top + (bot - top) * sy;
}

struct plob_mat_eval {
    const plob_mat *m;
    const matinst *in;
    int *sid;                  /* per node (by uid): its stage, or -1 */
    int w, h;
    double W, H, dx, dy;
    double *xs, *ys;           /* texel centers */
    int nstage;
    fnode **stage;
    int *last_use;
    float **buf;
    int nouts;
    int out_ch[PLOB_CH_COUNT + 1];
    fnode *outs[PLOB_CH_COUNT + 1];
    /* per stage: blur kernels, images */
    double **kern;
    int *kern_k;
    float **img;
    int *imgw, *imgh;
    size_t cur, peak;
};

static void gen_point(const plob_mat_eval *ev, const fnode *n, double x, double y, double *o) {
    double tu = x / ev->W, tv = y / ev->H;
    long nx = n->ip[1], ny = n->ip[2];
    uint32_t seed = (uint32_t)n->ip[0];
    switch (n->op) {
    case FN_VALUE: {
        long ix, iy;
        double sx = fade5(mat_lattice(tu * (double)nx, nx, &ix)), sy = fade5(mat_lattice(tv * (double)ny, ny, &iy));
        double a = unit32(mhash((uint32_t)wrapl(ix, nx), (uint32_t)wrapl(iy, ny), seed));
        double b = unit32(mhash((uint32_t)wrapl(ix + 1, nx), (uint32_t)wrapl(iy, ny), seed));
        double c = unit32(mhash((uint32_t)wrapl(ix, nx), (uint32_t)wrapl(iy + 1, ny), seed));
        double d = unit32(mhash((uint32_t)wrapl(ix + 1, nx), (uint32_t)wrapl(iy + 1, ny), seed));
        double top = a + (b - a) * sx, bot = c + (d - c) * sx;
        o[0] = top + (bot - top) * sy;
        return;
    }
    case FN_PERLIN: o[0] = 0.5 + 0.70710678118654752 * perlin_raw(tu, tv, nx, ny, seed); return;
    case FN_FBM: {
        double sum = 0, norm = 0, amp = 1;
        int k;
        for (k = 0; k < n->ip[3]; k++) {
            sum += amp * perlin_raw(tu, tv, nx << k, ny << k, seed + (uint32_t)k);
            norm += amp;
            amp *= n->p[0];
        }
        o[0] = 0.5 + 0.70710678118654752 * (sum / norm);
        return;
    }
    case FN_WHITE: {
        long ix, iy;
        mat_lattice(tu * (double)nx, nx, &ix);
        mat_lattice(tv * (double)ny, ny, &iy);
        o[0] = unit32(mhash((uint32_t)wrapl(ix, nx), (uint32_t)wrapl(iy, ny), seed));
        return;
    }
    case FN_CELLS: {
        double X = dm_fmod(tu * (double)nx, (double)nx), Y = dm_fmod(tv * (double)ny, (double)ny), f1 = 1e300, f2 = 1e300, id = 0;
        long ix = (long)dm_floor(X), iy = (long)dm_floor(Y);
        int i, j;
        for (j = -1; j <= 1; j++)
            for (i = -1; i <= 1; i++) {
                long cx = ix + i, cy = iy + j, wx = wrapl(cx, nx), wy = wrapl(cy, ny);
                uint32_t hh = mhash((uint32_t)wx, (uint32_t)wy, seed);
                double px = (double)cx + 0.5 + ((hh & 0xffffu) / 65536.0 - 0.5) * n->p[0];
                double py = (double)cy + 0.5 + ((hh >> 16) / 65536.0 - 0.5) * n->p[0];
                double ddx = px - X, ddy = py - Y, d = dm_sqrt(ddx * ddx + ddy * ddy);
                if (d < f1) {
                    f2 = f1;
                    f1 = d;
                    id = (double)wy * (double)nx + (double)wx;
                } else if (d < f2) f2 = d;
            }
        o[0] = n->ip[4] == CELL_DISTANCE ? f1 : n->ip[4] == CELL_EDGE ? f2 - f1 : id;
        return;
    }
    case FN_BRICKS: {
        long cols = n->ip[1], rows = n->ip[2], r, c;
        double bw = ev->W / (double)cols, bh = ev->H / (double)rows, yy = mat_wrap_tile(y, ev->H), xx, shift, lx, ly, d, half;
        r = (long)dm_floor(yy / bh);
        if (r >= rows) r = rows - 1;
        if (r < 0) r = 0;
        if (n->ip[3]) shift = unit32(mhash((uint32_t)r, 0x68bc21ebu, seed)) * bw; /* planks */
        else {
            double t = (double)r * n->p[1];
            shift = (t - dm_floor(t)) * bw;
        }
        xx = mat_wrap_tile(x - shift, ev->W);
        c = (long)dm_floor(xx / bw);
        if (c >= cols) c = cols - 1;
        if (c < 0) c = 0;
        lx = xx - (double)c * bw;
        ly = yy - (double)r * bh;
        d = dm_min(dm_min(lx, bw - lx), dm_min(ly, bh - ly)) - n->p[2] / 2;
        half = dm_min(bw, bh) / 2 - n->p[2] / 2;
        switch (n->ip[4]) {
        case BR_HEIGHT: o[0] = d <= 0 ? 0 : n->p[3] > 0 ? dm_min(1, d / n->p[3]) : 1; return;
        case BR_MORTAR: o[0] = d <= 0 ? 1 : 0; return;
        case BR_EDGE: o[0] = d <= 0 || !(half > 0) ? 0 : 1 - dm_min(1, d / half); return;
        case BR_ID: o[0] = (double)r * (double)cols + (double)c; return;
        case BR_X: o[0] = lx / bw; return;
        default: o[0] = ly / bh; return;
        }
    }
    case FN_PGRADIENT: {
        double t = n->ip[0] ? tv : tu;
        t = t - dm_floor(t);
        o[0] = n->ip[1] ? 1 - dm_abs(2 * t - 1) : t;
        return;
    }
    default: o[0] = 0; return;
    }
}

static void raster_sample(const plob_mat_eval *ev, const fnode *f, double x, double y, double *o);

/* the position a coordinate transform reads its source at */
static void xform_pos(const plob_mat_eval *ev, const fnode *n, double x, double y, const double in[4][3], double *X, double *Y) {
    switch (n->op) {
    case FN_WARP:
        *X = x + (in[1][0] - 0.5) * n->p[0];
        *Y = y + (in[2][0] - 0.5) * n->p[0];
        return;
    case FN_TILE:
        *X = x * n->ip[0];
        *Y = y * n->ip[1];
        return;
    case FN_SAMPLE:
        *X = in[1][0];
        *Y = in[2][0];
        return;
    default: { /* transform: scale, then rotate in the tile, then offset */
        double sx = x * n->ip[1], sy = y * n->ip[1], rx, ry;
        switch (n->ip[0]) {
        case 1: rx = sy; ry = ev->W - sx; break;
        case 2: rx = ev->W - sx; ry = ev->H - sy; break;
        case 3: rx = ev->H - sy; ry = sx; break;
        default: rx = sx; ry = sy; break;
        }
        *X = rx + n->p[0];
        *Y = ry + n->p[1];
        return;
    }
    }
}

static double f1(int fn, double x) {
    switch (fn) {
    case F1_ABS: return dm_abs(x);
    case F1_SQRT: return dm_sqrt(x > 0 ? x : 0);
    case F1_FLOOR: return dm_floor(x);
    case F1_CEIL: return dm_ceil(x);
    case F1_ROUND: return dm_round(x);
    case F1_TRUNC: return dm_trunc(x);
    case F1_SIGN: return x > 0 ? 1 : x < 0 ? -1 : 0;
    case F1_EXP: return x > 700 ? 0 : dm_exp(x);
    case F1_LOG: return x > 0 ? dm_log(x) : 0;
    case F1_SIND: return dm_sind(x);
    case F1_COSD: return dm_cosd(x);
    case F1_TAND: return dm_tand(x);
    case F1_ASIND: return dm_asind(x < -1 ? -1 : x > 1 ? 1 : x);
    case F1_ACOSD: return dm_acosd(x < -1 ? -1 : x > 1 ? 1 : x);
    default: return dm_atand(x);
    }
}

/* A texel-wise node from its inputs' values at the texel (each already binary32), into o. */
static void apply(const fnode *n, const double in[4][3], double *o) {
    int c, nc = n->nc;
#define IN(k, c) in[k][(c) < n->in[k]->nc ? (c) : 0]
    switch (n->op) {
    case FN_COMP: o[0] = in[0][n->ip[0]]; return;
    case FN_PACK:
        for (c = 0; c < nc; c++) o[c] = in[c][0];
        return;
    case FN_LT: o[0] = in[0][0] < in[1][0]; return;
    case FN_GT: o[0] = in[0][0] > in[1][0]; return;
    case FN_LE: o[0] = in[0][0] <= in[1][0]; return;
    case FN_GE: o[0] = in[0][0] >= in[1][0]; return;
    case FN_RANDOM: { /* the rounded id modulo 2^32 */
        double id = dm_fmod(dm_floor(in[0][0] + 0.5), 4294967296.0);
        if (id < 0) id += 4294967296.0;
        o[0] = unit32(mhash((uint32_t)id, 0x2545f491u, (uint32_t)n->ip[0]));
        return;
    }
    case FN_GRADIENT: {
        double t = in[0][0], seg;
        int k, cnt = n->ntable;
        t = t < 0 ? 0 : t > 1 ? 1 : t;
        seg = t * (cnt - 1);
        k = (int)dm_floor(seg);
        if (k > cnt - 2) k = cnt - 2;
        for (c = 0; c < 3; c++) {
            double a = n->table[3 * k + c], b = n->table[3 * (k + 1) + c];
            o[c] = a + (b - a) * (seg - k);
        }
        return;
    }
    default: break;
    }
    for (c = 0; c < nc; c++) {
        double a = IN(0, c), b = n->nin > 1 ? IN(1, c) : 0, t = n->nin > 2 ? IN(2, c) : 0, r;
        switch (n->op) {
        case FN_ADD: r = a + b; break;
        case FN_SUB: r = a - b; break;
        case FN_MUL: r = a * b; break;
        case FN_DIV: r = a / b; break;
        case FN_MOD: r = b != 0 ? dm_fmod(a, b) : 0; break;
        case FN_NEG: r = -a; break;
        case FN_FN1: r = f1(n->ip[0], a); break;
        case FN_POW: r = dm_pow(a, b); break;
        case FN_ATAN2: r = dm_atan2d(a, b); break;
        case FN_HYPOT: r = dm_hypot(a, b); break;
        case FN_MIN: r = a < b ? a : b; break;
        case FN_MAX: r = a > b ? a : b; break;
        case FN_CLAMP: r = a < b ? b : a > t ? t : a; break;
        case FN_MIX: r = a + (b - a) * t; break;
        case FN_LEVELS: {
            double u = (a - n->p[0]) / (n->p[1] - n->p[0]);
            u = u < 0 ? 0 : u > 1 ? 1 : u;
            if (n->p[2] != 1) u = dm_pow(u, 1 / n->p[2]);
            r = n->p[3] + (n->p[4] - n->p[3]) * u;
            break;
        }
        case FN_CURVE: {
            const double *p = n->table;
            int k, cnt = n->ntable;
            if (a <= p[0]) r = p[1];
            else if (a >= p[2 * (cnt - 1)]) r = p[2 * (cnt - 1) + 1];
            else {
                for (k = 1; k < cnt - 1 && a > p[2 * k]; k++) {
                }
                r = p[2 * k - 1] + (p[2 * k + 1] - p[2 * k - 1]) * ((a - p[2 * k - 2]) / (p[2 * k] - p[2 * k - 2]));
            }
            break;
        }
        case FN_BLEND: {
            double s;
            switch (n->ip[0]) {
            case BM_MULTIPLY: s = a * b; break;
            case BM_SCREEN: s = 1 - (1 - a) * (1 - b); break;
            case BM_OVERLAY: s = a < 0.5 ? 2 * a * b : 1 - 2 * (1 - a) * (1 - b); break;
            case BM_ADD: s = a + b; break;
            case BM_SUBTRACT: s = a - b; break;
            case BM_LIGHTEN: s = a > b ? a : b; break;
            case BM_DARKEN: s = a < b ? a : b; break;
            default: s = dm_abs(a - b); break;
            }
            r = a + (s - a) * in[2][0];
            break;
        }
        default: r = 0; break;
        }
        o[c] = r;
    }
#undef IN
}

static int is_texelwise(int op) {
    return (op >= FN_ADD && op <= FN_PACK) || op == FN_LEVELS || op == FN_CURVE || op == FN_GRADIENT || op == FN_BLEND || op == FN_RANDOM;
}

static int is_xform(int op) { return op == FN_WARP || op == FN_TRANSFORM || op == FN_TILE || op == FN_SAMPLE; }

/* A continuous node at any point: binary32 values, as doubles. */
static void point(const plob_mat_eval *ev, const fnode *n, double x, double y, double *o) {
    double in[4][3], t[3];
    int k, c;
    if (n->op == FN_CONST) {
        for (c = 0; c < n->nc; c++) o[c] = n->p[c];
        return;
    }
    if (n->op == FN_POSX || n->op == FN_POSY) {
        o[0] = r32(n->op == FN_POSX ? x : y);
        return;
    }
    if (is_xform(n->op)) {
        double X, Y;
        for (k = 1; k < n->nin; k++) point(ev, n->in[k], x, y, in[k]);
        xform_pos(ev, n, x, y, (const double(*)[3])in, &X, &Y);
        point(ev, n->in[0], X, Y, t);
    } else if (is_texelwise(n->op)) {
        for (k = 0; k < n->nin; k++) point(ev, n->in[k], x, y, in[k]);
        apply(n, (const double(*)[3])in, t);
    } else gen_point(ev, n, x, y, t);
    for (c = 0; c < n->nc; c++) o[c] = r32(t[c]);
}

/* a stage's value at texel (i, j), component c (broadcast for gray) */
static double fetch(const plob_mat_eval *ev, const fnode *n, int i, int j, int c) {
    if (c >= n->nc) c = 0;
    if (ev->sid[n->uid] < 0) { /* constant or coordinate: no buffer */
        if (n->op == FN_CONST) return n->p[c];
        return r32(n->op == FN_POSX ? ev->xs[i] : ev->ys[j]);
    }
    return ev->buf[ev->sid[n->uid]][((size_t)j * (size_t)ev->w + (size_t)i) * (size_t)n->nc + (size_t)c];
}

static void raster_sample(const plob_mat_eval *ev, const fnode *f, double x, double y, double *o) {
    long x0, y0;
    double fx = mat_lattice(x / ev->W * ev->w - 0.5, ev->w, &x0), fy = mat_lattice(y / ev->H * ev->h - 0.5, ev->h, &y0);
    int i0 = (int)wrapl(x0, ev->w), j0 = (int)wrapl(y0, ev->h), i1 = (int)wrapl(x0 + 1, ev->w), j1 = (int)wrapl(y0 + 1, ev->h);
    int c;
    for (c = 0; c < f->nc; c++) {
        double a = fetch(ev, f, i0, j0, c), b = fetch(ev, f, i1, j0, c), cc = fetch(ev, f, i0, j1, c), d = fetch(ev, f, i1, j1, c);
        double top = a + (b - a) * fx, bot = cc + (d - cc) * fx;
        o[c] = top + (bot - top) * fy;
    }
}

static void stage_row(plob_mat_eval *ev, int s, int j) {
    fnode *n = ev->stage[s];
    float *out = ev->buf[s] + (size_t)j * (size_t)ev->w * (size_t)n->nc;
    double in[4][3], t[3];
    int i, k, c, w = ev->w, h = ev->h;
    for (i = 0; i < w; i++) {
        switch (n->op) {
        case FN_CONST:
        case FN_POSX:
        case FN_POSY: point(ev, n, ev->xs[i], ev->ys[j], t); break;
        case FN_BLURX:
        case FN_BLURY: {
            const double *wk = ev->kern[s];
            int K = ev->kern_k[s];
            double norm = 0;
            for (c = 0; c < n->nc; c++) t[c] = 0;
            for (k = -K; k <= K; k++) {
                int ii = n->op == FN_BLURX ? (int)wrapl(i + k, w) : i, jj = n->op == FN_BLURY ? (int)wrapl(j + k, h) : j;
                for (c = 0; c < n->nc; c++) t[c] += wk[k + K] * fetch(ev, n->in[0], ii, jj, c);
                norm += wk[k + K];
            }
            for (c = 0; c < n->nc; c++) t[c] /= norm;
            break;
        }
        case FN_NORMAL: {
            double hx = (fetch(ev, n->in[0], (int)wrapl(i + 1, w), j, 0) - fetch(ev, n->in[0], (int)wrapl(i - 1, w), j, 0)) / (2 * ev->dx);
            double hy = (fetch(ev, n->in[0], i, (int)wrapl(j + 1, h), 0) - fetch(ev, n->in[0], i, (int)wrapl(j - 1, h), 0)) / (2 * ev->dy);
            double nx = -hx * n->p[0], ny = hy * n->p[0], l = dm_sqrt(nx * nx + ny * ny + 1);
            t[0] = nx / l;
            t[1] = ny / l;
            t[2] = 1 / l;
            break;
        }
        case FN_AO: {
            static const int DX[8] = {1, 1, 0, -1, -1, -1, 0, 1}, DY[8] = {0, 1, 1, 1, 0, -1, -1, -1};
            double h0 = fetch(ev, n->in[0], i, j, 0), occ = 0;
            for (k = 0; k < 8; k++) {
                double step = dm_sqrt(DX[k] * DX[k] * ev->dx * ev->dx + DY[k] * DY[k] * ev->dy * ev->dy), best = 0;
                int st;
                for (st = 1; st <= 1 << 20 && st * step <= n->p[0]; st *= 2) {
                    double dz = fetch(ev, n->in[0], (int)wrapl(i + DX[k] * st, w), (int)wrapl(j + DY[k] * st, h), 0) - h0, dist = st * step;
                    double sn = dz / dm_sqrt(dz * dz + dist * dist);
                    if (sn > best) best = sn;
                }
                occ += best;
            }
            t[0] = 1 - occ / 8;
            break;
        }
        case FN_IMAGE: {
            const float *im = ev->img[s];
            int iw = ev->imgw[s], ih = ev->imgh[s];
            double gx = ev->xs[i] / ev->W * iw - 0.5, gy = ev->ys[j] / ev->H * ih - 0.5, x0 = dm_floor(gx), y0 = dm_floor(gy);
            double fx = gx - x0, fy = gy - y0;
            int i0 = (int)wrapl((long)x0, iw), j0 = (int)wrapl((long)y0, ih), i1 = (int)wrapl((long)x0 + 1, iw), j1 = (int)wrapl((long)y0 + 1, ih);
            for (c = 0; c < 3; c++) {
                double a = im[3 * ((size_t)j0 * iw + i0) + c], b = im[3 * ((size_t)j0 * iw + i1) + c];
                double cc = im[3 * ((size_t)j1 * iw + i0) + c], d = im[3 * ((size_t)j1 * iw + i1) + c];
                double top = a + (b - a) * fx, bot = cc + (d - cc) * fx;
                t[c] = top + (bot - top) * fy;
            }
            break;
        }
        default:
            if (is_xform(n->op)) {
                double X, Y;
                for (k = 1; k < n->nin; k++)
                    for (c = 0; c < n->in[k]->nc; c++) in[k][c] = fetch(ev, n->in[k], i, j, c);
                xform_pos(ev, n, ev->xs[i], ev->ys[j], (const double(*)[3])in, &X, &Y);
                if (n->in[0]->raster) raster_sample(ev, n->in[0], X, Y, t);
                else point(ev, n->in[0], X, Y, t);
            } else if (is_texelwise(n->op)) {
                for (k = 0; k < n->nin; k++)
                    for (c = 0; c < n->in[k]->nc; c++) in[k][c] = fetch(ev, n->in[k], i, j, c);
                apply(n, (const double(*)[3])in, t);
            } else gen_point(ev, n, ev->xs[i], ev->ys[j], t);
            break;
        }
        for (c = 0; c < n->nc; c++) out[(size_t)i * (size_t)n->nc + (size_t)c] = r32(t[c]);
    }
}

/* ------------------------------------------------------------------ planning the stages */

/* Stages: every node whose values are read from a buffer, inputs first (depth-first, inputs in
 * order). Constants and coordinates need no buffer unless they are an output. */
static void plan(plob_mat_eval *ev, fnode *n, int force) {
    int k;
    if (ev->sid[n->uid] >= 0) return;
    if (!force && (n->op == FN_CONST || n->op == FN_POSX || n->op == FN_POSY)) return;
    for (k = 0; k < n->nin; k++) {
        fnode *src = n->in[k];
        if (k == 0 && is_xform(n->op) && !src->raster) continue; /* read by point evaluation */
        plan(ev, src, 0);
    }
    ev->stage = (fnode **)pl_realloc(ev->stage, sizeof(fnode *) * (size_t)(ev->nstage + 1));
    ev->sid[n->uid] = ev->nstage;
    ev->stage[ev->nstage++] = n;
}

static int ev_fail(plob_mat_eval *ev, char *err, size_t errlen, const char *fmt, ...) {
    va_list ap;
    (void)ev;
    if (err && errlen) {
        va_start(ap, fmt);
        vsnprintf(err, errlen, fmt, ap);
        va_end(ap);
    }
    return 0;
}

static void ev_free(plob_mat_eval *ev) {
    int s;
    if (!ev) return;
    for (s = 0; s < ev->nstage; s++) {
        pl_free(ev->buf[s]);
        pl_free(ev->kern[s]);
        pl_free(ev->img[s]);
    }
    pl_free(ev->sid);
    pl_free(ev->stage);
    pl_free(ev->last_use);
    pl_free(ev->buf);
    pl_free(ev->kern);
    pl_free(ev->kern_k);
    pl_free(ev->img);
    pl_free(ev->imgw);
    pl_free(ev->imgh);
    pl_free(ev->xs);
    pl_free(ev->ys);
    pl_free(ev);
}

static plob_mat_eval *begin(const plob_mat *m, fnode **outs, const int *chs, int nouts, int w, int h, const plob_host *host, char *err,
                            size_t errlen) {
    plob_mat_eval *ev;
    const matinst *in = m->inst;
    int s, i, k;
    size_t live = 0;
    if (err && errlen) err[0] = 0;
    if (!m->inst || m->nerrors) {
        ev_fail(NULL, err, errlen, "the material has errors");
        return NULL;
    }
    if (w < 1 || h < 1 || w > 16384 || h > 16384) {
        ev_fail(NULL, err, errlen, "the grid is 1..16384 texels on a side");
        return NULL;
    }
    ev = (plob_mat_eval *)pl_realloc(NULL, sizeof *ev);
    memset(ev, 0, sizeof *ev);
    ev->m = m;
    ev->in = in;
    ev->w = w;
    ev->h = h;
    ev->W = in->W;
    ev->H = in->H;
    ev->dx = in->W / w;
    ev->dy = in->H / h;
    ev->xs = (double *)pl_realloc(NULL, sizeof(double) * (size_t)w);
    ev->ys = (double *)pl_realloc(NULL, sizeof(double) * (size_t)h);
    for (i = 0; i < w; i++) ev->xs[i] = (in->W * (2.0 * i + 1)) / (2.0 * w);
    for (i = 0; i < h; i++) ev->ys[i] = (in->H * (2.0 * i + 1)) / (2.0 * h);
    for (k = 0; k < nouts; k++) {
        ev->outs[k] = outs[k];
        ev->out_ch[k] = chs[k];
    }
    ev->nouts = nouts;
    ev->sid = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(in->nnodes + 1));
    for (k = 0; k < in->nnodes; k++) ev->sid[k] = -1;
    for (k = 0; k < nouts; k++) plan(ev, outs[k], 1);
    ev->last_use = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(ev->nstage + 1));
    ev->buf = (float **)pl_realloc(NULL, sizeof(float *) * (size_t)(ev->nstage + 1));
    ev->kern = (double **)pl_realloc(NULL, sizeof(double *) * (size_t)(ev->nstage + 1));
    ev->kern_k = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(ev->nstage + 1));
    ev->img = (float **)pl_realloc(NULL, sizeof(float *) * (size_t)(ev->nstage + 1));
    ev->imgw = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(ev->nstage + 1));
    ev->imgh = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(ev->nstage + 1));
    for (s = 0; s < ev->nstage; s++) {
        ev->last_use[s] = s;
        ev->buf[s] = NULL;
        ev->kern[s] = NULL;
        ev->kern_k[s] = 0;
        ev->img[s] = NULL;
        ev->imgw[s] = ev->imgh[s] = 0;
    }
    /* the last stage that reads each buffer; outputs are kept to the end */
    for (s = 0; s < ev->nstage; s++) {
        fnode *n = ev->stage[s];
        for (k = 0; k < n->nin; k++)
            if (ev->sid[n->in[k]->uid] >= 0 && !(k == 0 && is_xform(n->op) && !n->in[0]->raster) && s > ev->last_use[ev->sid[n->in[k]->uid]])
                ev->last_use[ev->sid[n->in[k]->uid]] = s;
    }
    for (k = 0; k < nouts; k++) ev->last_use[ev->sid[outs[k]->uid]] = ev->nstage;
    for (s = 0; s < ev->nstage; s++) { /* peak memory, simulated */
        live += sizeof(float) * (size_t)w * (size_t)h * (size_t)ev->stage[s]->nc;
        if (live > ev->peak) ev->peak = live;
        for (k = 0; k <= s; k++)
            if (ev->last_use[k] == s) live -= sizeof(float) * (size_t)w * (size_t)h * (size_t)ev->stage[k]->nc;
    }
    /* images: fetched and decoded now */
    for (s = 0; s < ev->nstage; s++) {
        fnode *n = ev->stage[s];
        if (n->op == FN_IMAGE) {
            char id[1024], why[300];
            plob_bytes b;
            uint16_t *px;
            int iw, ih;
            size_t q;
            if (!host || !host->resolve || !host->fetch) {
                ev_free(ev);
                ev_fail(NULL, err, errlen, "image '%s' (line %d): no host was given to read files", n->str, n->line);
                return NULL;
            }
            why[0] = 0;
            memset(&b, 0, sizeof b);
            if (host->resolve(host->user, m->p->filename, n->str, id, sizeof id, why, sizeof why) != 0 ||
                host->fetch(host->user, id, &b, why, sizeof why) != 0) {
                ev_free(ev);
                ev_fail(NULL, err, errlen, "image '%s': %s", n->str, why[0] ? why : "can't read it");
                return NULL;
            }
            k = plob_png_decode(b.data, b.size, -1, &iw, &ih, &px, why, sizeof why);
            if (host->release) host->release(host->user, id, &b);
            if (k != 0) {
                ev_free(ev);
                ev_fail(NULL, err, errlen, "image '%s': %s", n->str, why);
                return NULL;
            }
            ev->img[s] = (float *)pl_realloc(NULL, sizeof(float) * (size_t)iw * (size_t)ih * 3);
            for (q = 0; q < (size_t)iw * (size_t)ih; q++)
                for (k = 0; k < 3; k++) {
                    double x = px[4 * q + (size_t)k] / 65535.0;
                    ev->img[s][3 * q + (size_t)k] = r32(n->ip[0] ? x : x <= 0.04045 ? x / 12.92 : dm_pow((x + 0.055) / 1.055, 2.4));
                }
            ev->imgw[s] = iw;
            ev->imgh[s] = ih;
            plob_free(px);
        }
    }
    return ev;
}

/* ------------------------------------------------------------------ the API */

const char *const *plob_mat_supported_versions(void) {
    static const char *const v[] = {"0.1", NULL};
    return v;
}

plob_mat *plob_mat_load(const char *source, size_t len, const char *filename) {
    plob_mat *m = (plob_mat *)pl_realloc(NULL, sizeof(plob_mat));
    memset(m, 0, sizeof *m);
    m->p = pl_parse_kind(source, len, filename, PL_PROG_MATERIAL);
    instantiate(m);
    return m;
}

void plob_mat_free(plob_mat *m) {
    if (!m) return;
    if (m->inst) {
        pl_arena_free(&m->inst->A);
        pl_free(m->inst->let_names);
        pl_free(m->inst->let_nodes);
        pl_free(m->inst->refs);
        pl_free(m->inst->gens);
        pl_free(m->inst);
    }
    pl_free(m->params);
    pl_free(m->diags);
    pl_free(m->p->diags);
    pl_free(m->p->refs);
    pl_arena_free(&m->p->arena);
    pl_free(m->p);
    pl_free(m);
}

int plob_mat_ok(const plob_mat *m) { return m->nerrors == 0; }
const char *pl_mat_version(const plob_mat *m) { return m->p->version; }
int plob_mat_diag_count(const plob_mat *m) { return m->ndiags; }
const plob_diag *plob_mat_diag(const plob_mat *m, int i) { return &m->diags[i]; }

plob_mat_info plob_mat_get_info(const plob_mat *m) {
    plob_mat_info info;
    double rw = dm_round(m->inst->W / m->inst->texel), rh = dm_round(m->inst->H / m->inst->texel);
    memset(&info, 0, sizeof info);
    info.name = m->inst->name ? m->inst->name : "";
    info.tile[0] = m->inst->W;
    info.tile[1] = m->inst->H;
    info.texel = m->inst->texel;
    info.ref_width = rw < 1 ? 1 : rw > 16384 ? 16384 : (int)rw;
    info.ref_height = rh < 1 ? 1 : rh > 16384 ? 16384 : (int)rh;
    info.height[0] = m->inst->hlo;
    info.height[1] = m->inst->hhi;
    return info;
}

int plob_mat_param_count(const plob_mat *m) { return m->nparams; }

plob_mat_param plob_mat_param_get(const plob_mat *m, int i) {
    plob_mat_param p;
    const mparam *mp = &m->params[i];
    memset(&p, 0, sizeof p);
    p.name = mp->name;
    p.ncomp = mp->ncomp;
    p.is_switch = mp->is_switch;
    memcpy(p.value, mp->value, sizeof p.value);
    p.has_range = mp->has_range;
    memcpy(p.range, mp->range, sizeof p.range);
    p.overridden = mp->overridden;
    return p;
}

int plob_mat_set_param(plob_mat *m, const char *name, const double *value, int n, char *err, size_t errlen) {
    mparam *mp = find_param(m, name);
    int k;
    if (!mp) {
        if (err && errlen) snprintf(err, errlen, "there is no parameter '%s'", name);
        return 1;
    }
    if (n != mp->ncomp) {
        if (err && errlen) snprintf(err, errlen, "parameter '%s' has %d value%s", name, mp->ncomp, mp->ncomp == 1 ? "" : "s");
        return 1;
    }
    for (k = 0; k < n; k++) mp->value[k] = mp->is_switch ? (value[k] != 0) : value[k];
    mp->overridden = 1;
    instantiate(m);
    if (m->nerrors) {
        if (err && errlen) snprintf(err, errlen, "with %s = %g the material has errors", name, value[0]);
        return 1;
    }
    return 0;
}

int plob_mat_reference_count(const plob_mat *m) { return m->inst->nrefs; }
plob_reference plob_mat_reference(const plob_mat *m, int i) { return m->inst->refs[i]; }
int plob_mat_channel_given(const plob_mat *m, int ch) { return ch >= 0 && ch < PLOB_CH_COUNT && m->inst->given[ch]; }
int plob_mat_node_count(const plob_mat *m) { return m->inst->nlets; }
const char *plob_mat_node_name(const plob_mat *m, int i) { return m->inst->let_names[i]; }

plob_mat_eval *plob_mat_begin(const plob_mat *m, int w, int h, uint32_t channels, const plob_host *host, char *err, size_t errlen) {
    fnode *outs[PLOB_CH_COUNT];
    int chs[PLOB_CH_COUNT], n = 0, k;
    if (!m->inst || m->nerrors) {
        if (err && errlen) snprintf(err, errlen, "the material has errors");
        return NULL;
    }
    for (k = 0; k < PLOB_CH_COUNT; k++)
        if (channels & (1u << k)) {
            outs[n] = m->inst->out[k];
            chs[n++] = k;
        }
    return begin(m, outs, chs, n, w, h, host, err, errlen);
}

plob_mat_eval *plob_mat_begin_node(const plob_mat *m, const char *let_name, int w, int h, const plob_host *host, char *err, size_t errlen) {
    int k, ch = PLOB_CH_NODE;
    if (!m->inst || m->nerrors) {
        if (err && errlen) snprintf(err, errlen, "the material has errors");
        return NULL;
    }
    for (k = 0; k < m->inst->nlets; k++)
        if (!strcmp(m->inst->let_names[k], let_name)) return begin(m, &m->inst->let_nodes[k], &ch, 1, w, h, host, err, errlen);
    if (err && errlen) snprintf(err, errlen, "there is no field named '%s'", let_name);
    return NULL;
}

int plob_mat_stage_count(const plob_mat_eval *e) { return e->nstage; }
int plob_mat_stage_parallel(const plob_mat_eval *e, int stage) {
    (void)e;
    (void)stage;
    return 1;
}

void plob_mat_stage_begin(plob_mat_eval *e, int s) {
    fnode *n = e->stage[s];
    int k;
    for (k = 0; k < s; k++) /* free what no later stage reads */
        if (e->buf[k] && e->last_use[k] < s) {
            pl_free(e->buf[k]);
            e->buf[k] = NULL;
        }
    e->buf[s] = (float *)pl_realloc(NULL, sizeof(float) * (size_t)e->w * (size_t)e->h * (size_t)n->nc);
    if (n->op == FN_BLURX || n->op == FN_BLURY) { /* Gaussian taps, sigma = radius / 2, in texels */
        double sig = n->p[0] / 2 / (n->op == FN_BLURX ? e->dx : e->dy);
        double span = dm_ceil(3 * sig);
        int K = span > 4096 ? 4096 : (int)span, j;
        e->kern_k[s] = K;
        e->kern[s] = (double *)pl_realloc(NULL, sizeof(double) * (size_t)(2 * K + 1));
        for (j = -K; j <= K; j++) e->kern[s][j + K] = dm_exp(-((double)j * j) / (2 * sig * sig));
    }
}

void plob_mat_rows(plob_mat_eval *e, int stage, int y0, int y1) {
    int j;
    if (y0 < 0) y0 = 0;
    if (y1 > e->h) y1 = e->h;
    for (j = y0; j < y1; j++) stage_row(e, stage, j);
}

void plob_mat_run(plob_mat_eval *e) {
    int s;
    for (s = 0; s < e->nstage; s++) {
        plob_mat_stage_begin(e, s);
        plob_mat_rows(e, s, 0, e->h);
    }
}

const float *plob_mat_channel(const plob_mat_eval *e, int ch, int *ncomp) {
    int k;
    for (k = 0; k < e->nouts; k++)
        if (e->out_ch[k] == ch) {
            if (ncomp) *ncomp = e->outs[k]->nc;
            return e->buf[e->sid[e->outs[k]->uid]];
        }
    if (ncomp) *ncomp = 0;
    return NULL;
}

static double srgb_encode(double x) { return x <= 0.0031308 ? 12.92 * x : 1.055 * dm_pow(x, 1 / 2.4) - 0.055; }

void plob_mat_encode(const plob_mat_eval *e, int ch, int bits, void *out) {
    int nsrc, c, nc = ch == PLOB_CH_NODE ? 0 : CH_NC[ch];
    const float *src = plob_mat_channel(e, ch, &nsrc);
    double mx = bits == 16 ? 65535 : 255;
    size_t q, count = (size_t)e->w * (size_t)e->h;
    if (!src) return;
    if (!nc) nc = nsrc;
    for (q = 0; q < count; q++)
        for (c = 0; c < nc; c++) {
            double x = src[q * (size_t)nsrc + (size_t)(c < nsrc ? c : 0)], t;
            long v;
            if (ch == PLOB_CH_NORMAL || ch == PLOB_CH_ANISOTROPY_DIRECTION) t = x * 0.5 + 0.5;
            else if (ch == PLOB_CH_HEIGHT) t = (x - e->in->hlo) / (e->in->hhi - e->in->hlo);
            else t = x;
            t = t < 0 ? 0 : t > 1 ? 1 : t;
            if (ch == PLOB_CH_BASECOLOR) t = srgb_encode(t);
            v = (long)dm_floor(t * mx + 0.5);
            if (bits == 16) ((uint16_t *)out)[q * (size_t)nc + (size_t)c] = (uint16_t)v;
            else ((uint8_t *)out)[q * (size_t)nc + (size_t)c] = (uint8_t)v;
        }
}

size_t plob_mat_peak_bytes(const plob_mat_eval *e) { return e->peak; }

void plob_mat_end(plob_mat_eval *e) { ev_free(e); }
