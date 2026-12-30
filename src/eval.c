/* Expression evaluation (spec/expressions.md) and binding of operation arguments. */
#include "internal.h"

#include <stdarg.h>
#include <stdio.h>


static void eerr(pl_eval *E, int line, int col, const char *fmt, ...) PL_NORETURN PL_PRINTF(4, 5);
static void eerr(pl_eval *E, int line, int col, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(E->err, 1024, fmt, ap);
    va_end(ap);
    E->err_line = line;
    E->err_col = col;
    if (!E->err_code) E->err_code = "type";
    longjmp(*E->jb, 1);
}

const char *pl_vkind_name(vkind k) {
    switch (k) {
    case V_NONE: return "nothing";
    case V_NUM: return "number";
    case V_BOOL: return "boolean";
    case V_STR: return "string";
    case V_LIST: return "list";
    case V_REC: return "record";
    case V_FUNC: return "function";
    case V_BUILTIN: return "built-in function";
    case V_ELEM: return "element";
    case V_METHOD: return "method";
    case V_FIELD: return "field";
    }
    return "?";
}

static value vnum(double x) {
    value v;
    v.k = V_NUM;
    v.u.n = x;
    return v;
}

static value vbool(int b) {
    value v;
    v.k = V_BOOL;
    v.u.b = b != 0;
    return v;
}

static value vlist_of(pl_arena *A, int n) {
    value v;
    v.k = V_LIST;
    v.u.l = PL_NEW(A, vlist, 1);
    v.u.l->n = n;
    v.u.l->items = PL_NEW(A, value, n + 1);
    return v;
}

static value vvec3(pl_arena *A, v3 p) {
    value v = vlist_of(A, 3);
    v.u.l->items[0] = vnum(p.x);
    v.u.l->items[1] = vnum(p.y);
    v.u.l->items[2] = vnum(p.z);
    return v;
}

static double finite_or_fail(pl_eval *E, double x, int line, int col) {
    if (x != x || x - x != 0) {
        E->err_code = "domain";
        eerr(E, line, col, "the result is not a finite number");
    }
    if (x == 0) x = 0; /* no negative zero in values */
    return x;
}

/* ------------------------------------------------------------------ builtins */

enum {
    B_ABS, B_SQRT, B_HYPOT, B_MIN, B_MAX, B_FLOOR, B_CEIL, B_ROUND, B_TRUNC, B_SIGN, B_POW, B_EXP, B_LOG,
    B_SIND, B_COSD, B_TAND, B_ASIND, B_ACOSD, B_ATAND, B_ATAN2D, B_CLAMP, B_LERP, B_LEN, B_LENGTH, B_DOT,
    B_CROSS, B_NORMALIZE, B_DIST, B_RANGE, B_MAP, B_CONCAT, B_SRGB, B_RGB, B_COUNT
};

static const struct {
    const char *name;
    int minargs, maxargs;
    const char *sig;
} builtins[B_COUNT] = {
    {"abs", 1, 1, "abs(x)"},
    {"sqrt", 1, 1, "sqrt(x)"},
    {"hypot", 2, 3, "hypot(x, y[, z])"},
    {"min", 1, 64, "min(a, b, ...) or min(list)"},
    {"max", 1, 64, "max(a, b, ...) or max(list)"},
    {"floor", 1, 1, "floor(x)"},
    {"ceil", 1, 1, "ceil(x)"},
    {"round", 1, 1, "round(x)"},
    {"trunc", 1, 1, "trunc(x)"},
    {"sign", 1, 1, "sign(x)"},
    {"pow", 2, 2, "pow(x, y)"},
    {"exp", 1, 1, "exp(x)"},
    {"log", 1, 1, "log(x)"},
    {"sind", 1, 1, "sind(degrees)"},
    {"cosd", 1, 1, "cosd(degrees)"},
    {"tand", 1, 1, "tand(degrees)"},
    {"asind", 1, 1, "asind(x)"},
    {"acosd", 1, 1, "acosd(x)"},
    {"atand", 1, 1, "atand(x)"},
    {"atan2d", 2, 2, "atan2d(y, x)"},
    {"clamp", 3, 3, "clamp(x, lo, hi)"},
    {"lerp", 3, 3, "lerp(a, b, t)"},
    {"len", 1, 1, "len(list)"},
    {"length", 1, 1, "length(vector)"},
    {"dot", 2, 2, "dot(a, b)"},
    {"cross", 2, 2, "cross(a, b)"},
    {"normalize", 1, 1, "normalize(vector)"},
    {"dist", 2, 2, "dist(a, b)"},
    {"range", 1, 2, "range(n) or range(a, b)"},
    {"map", 2, 2, "map(list, f)"},
    {"concat", 1, 64, "concat(a, b, ...), lists to join"},
    {"srgb", 1, 1, "srgb(x), x a screen value or a list of them, 0..1"},
    {"rgb", 1, 1, "rgb(hex), a hex color string, e.g. rgb('#9b4a36')"},
};

static const struct {
    const char *name, *hint;
} wrong_names[] = {
    {"sin", "trigonometry takes degrees: use sind"},
    {"cos", "trigonometry takes degrees: use cosd"},
    {"tan", "trigonometry takes degrees: use tand"},
    {"asin", "inverse trigonometry gives degrees: use asind"},
    {"acos", "inverse trigonometry gives degrees: use acosd"},
    {"atan", "inverse trigonometry gives degrees: use atand"},
    {"atan2", "inverse trigonometry gives degrees: use atan2d"},
    {"radians", "angles are always degrees: use sind/cosd/tand on degrees directly"},
    {"degrees", "angles are always degrees: asind/acosd/atand/atan2d already give degrees"},
    {"sqr", "use x * x"},
    {NULL, NULL},
};

static int find_builtin(const char *name) {
    int i;
    for (i = 0; i < B_COUNT; i++)
        if (!strcmp(builtins[i].name, name)) return i;
    return -1;
}

static double need_num(pl_eval *E, value v, int line, int col, const char *what) {
    if (v.k != V_NUM) eerr(E, line, col, "%s must be a number, not a %s", what, pl_vkind_name(v.k));
    return v.u.n;
}

static v3 need_vec3(pl_eval *E, value v, int line, int col, const char *what) {
    int i;
    double c[3];
    if (v.k != V_LIST || v.u.l->n != 3) eerr(E, line, col, "%s must be a vector [x, y, z]", what);
    for (i = 0; i < 3; i++) c[i] = need_num(E, v.u.l->items[i], line, col, what);
    return V3(c[0], c[1], c[2]);
}

static int is_numlist(value v) {
    int i;
    if (v.k != V_LIST) return 0;
    for (i = 0; i < v.u.l->n; i++)
        if (v.u.l->items[i].k != V_NUM) return 0;
    return 1;
}

/* A screen (sRGB) value as the linear one colors are given in */
static double srgb_decode(double x) { return x <= 0.04045 ? x / 12.92 : dm_pow((x + 0.055) / 1.055, 2.4); }

/* rgb('#9b4a36'): the hex digits of an sRGB color */
static value hex_color(pl_eval *E, const char *str, int line, int col) {
    const char *h = str[0] == '#' ? str + 1 : str;
    value r = vlist_of(E->A, 3);
    int k, j;
    if (strlen(h) != 6) eerr(E, line, col, "rgb takes six hex digits, e.g. '#9b4a36'");
    for (k = 0; k < 3; k++) {
        int d[2];
        for (j = 0; j < 2; j++) {
            char c = h[2 * k + j];
            d[j] = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d[j] < 0) eerr(E, line, col, "'%s' isn't a hex color", str);
        }
        r.u.l->items[k] = vnum(srgb_decode((d[0] * 16 + d[1]) / 255.0));
    }
    return r;
}

static value call_builtin(pl_eval *E, int b, const value *a, int n, int line, int col) {
    double x, y;
    int ai;
    if (n < builtins[b].minargs || n > builtins[b].maxargs)
        eerr(E, line, col, "%s takes %s", builtins[b].name, builtins[b].sig);
    for (ai = 0; ai < n; ai++)
        if (a[ai].k == V_FIELD) return pl_field_builtin(E, builtins[b].name, a, n, line, col);
    switch (b) {
    case B_MIN:
    case B_MAX: {
        const value *items = a;
        int cnt = n, i;
        double r;
        if (n == 1 && a[0].k == V_LIST) {
            items = a[0].u.l->items;
            cnt = a[0].u.l->n;
            if (cnt == 0) eerr(E, line, col, "%s of an empty list", builtins[b].name);
        }
        r = need_num(E, items[0], line, col, "the argument");
        for (i = 1; i < cnt; i++) {
            double v = need_num(E, items[i], line, col, "the argument");
            r = b == B_MIN ? dm_min(r, v) : dm_max(r, v);
        }
        return vnum(r);
    }
    case B_RANGE: { /* whole numbers lo, lo + 1, ... below hi */
        double lo = 0, hi = need_num(E, a[n - 1], line, col, "range's end");
        value r;
        int i, cnt;
        if (n == 2) lo = need_num(E, a[0], line, col, "range's start");
        if (lo != dm_floor(lo) || hi != dm_floor(hi)) eerr(E, line, col, "range takes whole numbers");
        if (hi - lo > 65536) eerr(E, line, col, "range of more than 65536 numbers");
        cnt = hi > lo ? (int)(hi - lo) : 0;
        r = vlist_of(E->A, cnt);
        for (i = 0; i < cnt; i++) r.u.l->items[i] = vnum(lo + i);
        return r;
    }
    case B_MAP: { /* f(item), or f(item, index) for a function of two parameters */
        value r, args[2];
        int i, two = a[1].k == V_FUNC && a[1].u.fn->nparams == 2;
        if (a[0].k != V_LIST) eerr(E, line, col, "map takes a list and a function: map(list, f)");
        r = vlist_of(E->A, a[0].u.l->n);
        for (i = 0; i < a[0].u.l->n; i++) {
            args[0] = a[0].u.l->items[i];
            args[1] = vnum(i);
            r.u.l->items[i] = pl_call(E, a[1], args, two ? 2 : 1, line, col);
        }
        return r;
    }
    case B_CONCAT: {
        value r;
        int i, j, cnt = 0;
        for (i = 0; i < n; i++) {
            if (a[i].k != V_LIST) eerr(E, line, col, "concat joins lists, not a %s", pl_vkind_name(a[i].k));
            if (a[i].u.l->n > 65536 - cnt) eerr(E, line, col, "concat makes a list of more than 65536 items");
            cnt += a[i].u.l->n;
        }
        r = vlist_of(E->A, cnt);
        for (i = 0, cnt = 0; i < n; i++)
            for (j = 0; j < a[i].u.l->n; j++) r.u.l->items[cnt++] = a[i].u.l->items[j];
        return r;
    }
    case B_SRGB: {
        value r;
        int i;
        if (a[0].k == V_NUM) return vnum(finite_or_fail(E, srgb_decode(a[0].u.n), line, col));
        if (!is_numlist(a[0])) eerr(E, line, col, "srgb takes a number or a list of numbers");
        r = vlist_of(E->A, a[0].u.l->n);
        for (i = 0; i < a[0].u.l->n; i++) r.u.l->items[i] = vnum(finite_or_fail(E, srgb_decode(a[0].u.l->items[i].u.n), line, col));
        return r;
    }
    case B_RGB:
        if (a[0].k != V_STR) eerr(E, line, col, "rgb takes a hex color string, e.g. rgb('#9b4a36')");
        return hex_color(E, a[0].u.s, line, col);
    case B_LEN:
        if (a[0].k == V_LIST) return vnum(a[0].u.l->n);
        if (a[0].k == V_STR) return vnum((double)strlen(a[0].u.s));
        eerr(E, line, col, "len takes a list");
    case B_LENGTH:
        if (!is_numlist(a[0])) eerr(E, line, col, "length takes a vector of numbers");
        {
            double s = 0;
            int i;
            for (i = 0; i < a[0].u.l->n; i++) s += a[0].u.l->items[i].u.n * a[0].u.l->items[i].u.n;
            return vnum(dm_sqrt(s));
        }
    case B_DOT:
        if (!is_numlist(a[0]) || !is_numlist(a[1]) || a[0].u.l->n != a[1].u.l->n)
            eerr(E, line, col, "dot takes two vectors of the same length");
        {
            double s = 0;
            int i;
            for (i = 0; i < a[0].u.l->n; i++) s += a[0].u.l->items[i].u.n * a[1].u.l->items[i].u.n;
            return vnum(finite_or_fail(E, s, line, col));
        }
    case B_CROSS: {
        v3 p = need_vec3(E, a[0], line, col, "cross's first argument");
        v3 q = need_vec3(E, a[1], line, col, "cross's second argument");
        return vvec3(E->A, v3_cross(p, q));
    }
    case B_NORMALIZE: {
        v3 p = need_vec3(E, a[0], line, col, "normalize's argument");
        if (v3_len2(p) == 0) eerr(E, line, col, "can't normalize a zero vector");
        return vvec3(E->A, v3_norm(p));
    }
    case B_DIST: {
        v3 p = need_vec3(E, a[0], line, col, "dist's first argument");
        v3 q = need_vec3(E, a[1], line, col, "dist's second argument");
        return vnum(v3_dist(p, q));
    }
    case B_LERP:
        if (a[0].k == V_LIST || a[1].k == V_LIST) {
            int i, cnt;
            value r;
            double t = need_num(E, a[2], line, col, "lerp's t");
            if (!is_numlist(a[0]) || !is_numlist(a[1]) || a[0].u.l->n != a[1].u.l->n)
                eerr(E, line, col, "lerp takes two numbers or two vectors of the same length");
            cnt = a[0].u.l->n;
            r = vlist_of(E->A, cnt);
            for (i = 0; i < cnt; i++) {
                double p = a[0].u.l->items[i].u.n, q = a[1].u.l->items[i].u.n;
                r.u.l->items[i] = vnum(finite_or_fail(E, p + (q - p) * t, line, col));
            }
            return r;
        }
        {
            double p = need_num(E, a[0], line, col, "lerp's a"), q = need_num(E, a[1], line, col, "lerp's b");
            double t = need_num(E, a[2], line, col, "lerp's t");
            return vnum(finite_or_fail(E, p + (q - p) * t, line, col));
        }
    default:
        break;
    }
    x = need_num(E, a[0], line, col, "the argument");
    y = n > 1 ? need_num(E, a[1], line, col, "the second argument") : 0;
    switch (b) {
    case B_ABS: return vnum(dm_abs(x));
    case B_SQRT:
        if (x < 0) {
            E->err_code = "domain";
            eerr(E, line, col, "sqrt of a negative number");
        }
        return vnum(dm_sqrt(x));
    case B_HYPOT:
        if (n == 3) {
            double z = need_num(E, a[2], line, col, "the third argument");
            return vnum(finite_or_fail(E, dm_sqrt(x * x + y * y + z * z), line, col));
        }
        return vnum(finite_or_fail(E, dm_hypot(x, y), line, col));
    case B_FLOOR: return vnum(dm_floor(x));
    case B_CEIL: return vnum(dm_ceil(x));
    case B_ROUND: return vnum(dm_round(x));
    case B_TRUNC: return vnum(dm_trunc(x));
    case B_SIGN: return vnum(x > 0 ? 1 : x < 0 ? -1 : 0);
    case B_POW: return vnum(finite_or_fail(E, dm_pow(x, y), line, col));
    case B_EXP: return vnum(finite_or_fail(E, dm_exp(x), line, col));
    case B_LOG:
        if (x <= 0) {
            E->err_code = "domain";
            eerr(E, line, col, "log of a number that isn't positive");
        }
        return vnum(dm_log(x));
    case B_SIND: return vnum(finite_or_fail(E, dm_sind(x), line, col));
    case B_COSD: return vnum(finite_or_fail(E, dm_cosd(x), line, col));
    case B_TAND: return vnum(finite_or_fail(E, dm_tand(x), line, col));
    case B_ASIND:
    case B_ACOSD:
        if (x < -1 || x > 1) {
            E->err_code = "domain";
            eerr(E, line, col, "%s takes a number in -1..1", builtins[b].name);
        }
        return vnum(b == B_ASIND ? dm_asind(x) : dm_acosd(x));
    case B_ATAND: return vnum(dm_atand(x));
    case B_ATAN2D: return vnum(finite_or_fail(E, dm_atan2d(x, y), line, col));
    case B_CLAMP: {
        double hi = need_num(E, a[2], line, col, "clamp's hi");
        return vnum(x < y ? y : x > hi ? hi : x);
    }
    default: break;
    }
    eerr(E, line, col, "internal: builtin %d", b);
}

/* ------------------------------------------------------------------ element views */

enum {
    M_HAS, M_FACING
};

static double edge_dihedral(pl_ctx *c, int e) {
    mesh *m = &c->m;
    v3 n0, n1;
    double d;
    if (mesh_edge_nfaces(m, e) != 2) return 0;
    n0 = mesh_face_normal(m, m->ef[m->ef_off[e]]);
    n1 = mesh_face_normal(m, m->ef[m->ef_off[e] + 1]);
    d = v3_dot(n0, n1);
    if (d > 1) d = 1;
    if (d < -1) d = -1;
    return dm_acosd(d);
}

static value elem_member(pl_eval *E, value obj, const char *name, int line, int col) {
    pl_ctx *c = E->ctx;
    mesh *m;
    int idx = obj.u.el.idx, k;
    if (!c) eerr(E, line, col, "elements exist only inside predicates");
    m = &c->m;
    mesh_adj(m);
    if (!strcmp(name, "has") || !strcmp(name, "facing")) {
        value v;
        v.k = V_METHOD;
        v.u.me.kind = obj.u.el.kind;
        v.u.me.idx = idx;
        v.u.me.method = name[0] == 'h' ? M_HAS : M_FACING;
        if (v.u.me.method == M_FACING && obj.u.el.kind != K_FACE) eerr(E, line, col, "only faces have facing()");
        return v;
    }
    if (obj.u.el.kind == K_FACE) {
        if (!strcmp(name, "center") || !strcmp(name, "x") || !strcmp(name, "y") || !strcmp(name, "z")) {
            v3 p = mesh_face_center(m, idx);
            if (name[0] == 'c') return vvec3(E->A, p);
            return vnum(name[0] == 'x' ? p.x : name[0] == 'y' ? p.y : p.z);
        }
        if (!strcmp(name, "normal")) return vvec3(E->A, mesh_face_normal(m, idx));
        if (!strcmp(name, "area")) return vnum(mesh_face_area(m, idx));
        if (!strcmp(name, "sides")) return vnum(m->fn[idx]);
        if (!strcmp(name, "material")) {
            value v;
            v.k = V_STR;
            v.u.s = c->mats[m->fmat[idx]];
            return v;
        }
        if (!strcmp(name, "smooth")) return vbool((m->fflags[idx] & FF_SMOOTH) != 0);
        eerr(E, line, col,
             "a face has x, y, z, center, normal, area, sides, material, smooth, has(tag), facing(dir[, tol]); not '%s'", name);
    }
    if (obj.u.el.kind == K_VERT) {
        v3 p = m->co[idx];
        if (!strcmp(name, "x")) return vnum(p.x);
        if (!strcmp(name, "y")) return vnum(p.y);
        if (!strcmp(name, "z")) return vnum(p.z);
        if (!strcmp(name, "co")) return vvec3(E->A, p);
        if (!strcmp(name, "valence")) return vnum(m->ve_off[idx + 1] - m->ve_off[idx]);
        if (!strcmp(name, "boundary")) {
            for (k = m->ve_off[idx]; k < m->ve_off[idx + 1]; k++)
                if (mesh_edge_nfaces(m, m->ve[k]) == 1) return vbool(1);
            return vbool(0);
        }
        if (!strcmp(name, "faces")) return vnum(m->vf_off[idx + 1] - m->vf_off[idx]);
        eerr(E, line, col, "a vertex has x, y, z, co, valence, faces, boundary, has(tag); not '%s'", name);
    }
    /* edge: idx is an adjacency edge index */
    {
        v3 a = m->co[m->ev[2 * idx]], b = m->co[m->ev[2 * idx + 1]];
        if (!strcmp(name, "x") || !strcmp(name, "y") || !strcmp(name, "z") || !strcmp(name, "mid")) {
            v3 p = v3_mid(a, b);
            if (name[0] == 'm') return vvec3(E->A, p);
            return vnum(name[0] == 'x' ? p.x : name[0] == 'y' ? p.y : p.z);
        }
        if (!strcmp(name, "a")) return vvec3(E->A, a);
        if (!strcmp(name, "b")) return vvec3(E->A, b);
        if (!strcmp(name, "length")) return vnum(v3_dist(a, b));
        if (!strcmp(name, "dir")) return vvec3(E->A, v3_norm(v3_sub(b, a)));
        if (!strcmp(name, "faces")) return vnum(mesh_edge_nfaces(m, idx));
        if (!strcmp(name, "boundary")) return vbool(mesh_edge_nfaces(m, idx) == 1);
        if (!strcmp(name, "angle")) return vnum(edge_dihedral(c, idx));
        if (!strcmp(name, "sharp")) return vbool((mesh_edge_flags(m, m->ev[2 * idx], m->ev[2 * idx + 1]) & EA_SHARP) != 0);
        if (!strcmp(name, "seam")) return vbool((mesh_edge_flags(m, m->ev[2 * idx], m->ev[2 * idx + 1]) & EA_SEAM) != 0);
        if (!strcmp(name, "axis")) {
            v3 d = v3_sub(b, a);
            value v;
            v.k = V_STR;
            v.u.s = "";
            if (d.y == 0 && d.z == 0 && d.x != 0) v.u.s = "x";
            else if (d.x == 0 && d.z == 0 && d.y != 0) v.u.s = "y";
            else if (d.x == 0 && d.y == 0 && d.z != 0) v.u.s = "z";
            return v;
        }
        eerr(E, line, col,
             "an edge has x, y, z, mid, a, b, length, dir, axis, faces, boundary, angle, sharp, seam, has(tag); not '%s'", name);
    }
}

static int elem_has_tag(pl_ctx *c, int kind, int idx, const char *tagname) {
    mesh *m = &c->m;
    int tag = pl_tag(c, tagname, 0), k;
    if (tag < 0) return 0;
    if (kind == K_FACE) return mesh_face_has_tag(m, idx, tag);
    if (kind == K_VERT) {
        for (k = m->vf_off[idx]; k < m->vf_off[idx + 1]; k++)
            if (mesh_face_has_tag(m, m->vf[k], tag)) return 1;
        return 0;
    }
    for (k = m->ef_off[idx]; k < m->ef_off[idx + 1]; k++)
        if (mesh_face_has_tag(m, m->ef[k], tag)) return 1;
    return 0;
}

static value call_method(pl_eval *E, value meth, const value *a, int n, int line, int col) {
    pl_ctx *c = E->ctx;
    if (meth.u.me.method == M_HAS) {
        if (n != 1 || a[0].k != V_STR) eerr(E, line, col, "has takes one tag name: has('name')");
        return vbool(elem_has_tag(c, meth.u.me.kind, meth.u.me.idx, a[0].u.s));
    }
    /* facing(dir[, tol]) */
    {
        v3 d, nrm;
        double tol = 5, cs;
        if (n < 1 || n > 2) eerr(E, line, col, "facing takes facing(direction[, tolerance degrees])");
        if (a[0].k == V_STR) {
            if (!pl_parse_dir(a[0].u.s, &d)) eerr(E, line, col, "'%s' is not a direction ('+x', '-z', ...)", a[0].u.s);
        } else {
            d = v3_norm(need_vec3(E, a[0], line, col, "the direction"));
        }
        if (n == 2) tol = need_num(E, a[1], line, col, "the tolerance");
        nrm = mesh_face_normal(&c->m, meth.u.me.idx);
        cs = dm_cosd(tol);
        return vbool(v3_dot(nrm, d) >= cs);
    }
}

/* ------------------------------------------------------------------ evaluation */

static value lookup(pl_eval *E, env *scope, const char *name, int line, int col) {
    env *s;
    int i, b;
    for (s = scope; s; s = s->parent)
        for (i = s->n - 1; i >= 0; i--)
            if (!strcmp(s->names[i], name)) return s->vals[i];
    b = find_builtin(name);
    if (b >= 0) {
        value v;
        v.k = V_BUILTIN;
        v.u.builtin = b;
        return v;
    }
    if (!strcmp(name, "PI")) return vnum(3.141592653589793);
    if (E->mat) {
        value v;
        if (pl_mat_name(E, name, &v)) return v;
    }
    E->err_code = "unknown-name";
    for (i = 0; wrong_names[i].name; i++)
        if (!strcmp(wrong_names[i].name, name)) eerr(E, line, col, "unknown name '%s': %s", name, wrong_names[i].hint);
    E->err_code = "unknown-name";
    eerr(E, line, col, "unknown name '%s'", name);
}

static int values_equal(pl_eval *E, value a, value b, int line, int col) {
    if (a.k != b.k) eerr(E, line, col, "can't compare a %s with a %s", pl_vkind_name(a.k), pl_vkind_name(b.k));
    switch (a.k) {
    case V_NUM: return a.u.n == b.u.n;
    case V_BOOL: return a.u.b == b.u.b;
    case V_STR: return !strcmp(a.u.s, b.u.s);
    case V_LIST: {
        int i;
        if (a.u.l->n != b.u.l->n) return 0;
        for (i = 0; i < a.u.l->n; i++)
            if (!values_equal(E, a.u.l->items[i], b.u.l->items[i], line, col)) return 0;
        return 1;
    }
    default: eerr(E, line, col, "can't compare %ss", pl_vkind_name(a.k));
    }
}

static double arith(pl_eval *E, int op, double x, double y, int line, int col) {
    double r;
    switch (op) {
    case TK_PLUS: r = x + y; break;
    case TK_MINUS: r = x - y; break;
    case TK_STAR: r = x * y; break;
    case TK_SLASH:
        if (y == 0) {
            E->err_code = "domain";
            eerr(E, line, col, "division by zero");
        }
        r = x / y;
        break;
    case TK_PCT:
        if (y == 0) {
            E->err_code = "domain";
            eerr(E, line, col, "remainder of division by zero");
        }
        r = dm_fmod(x, y);
        break;
    default: r = 0;
    }
    return finite_or_fail(E, r, line, col);
}

static value eval_binary(pl_eval *E, const expr *e, env *scope) {
    value a, b;
    int op = e->op;
    if (op == TK_AND || op == TK_OR) {
        a = pl_eval_expr(E, e->a, scope);
        if (a.k != V_BOOL) eerr(E, e->a->line, e->a->col, "`%s` needs true/false, not a %s", op == TK_AND ? "and" : "or", pl_vkind_name(a.k));
        if (op == TK_AND && !a.u.b) return a;
        if (op == TK_OR && a.u.b) return a;
        b = pl_eval_expr(E, e->b, scope);
        if (b.k != V_BOOL) eerr(E, e->b->line, e->b->col, "`%s` needs true/false, not a %s", op == TK_AND ? "and" : "or", pl_vkind_name(b.k));
        return b;
    }
    a = pl_eval_expr(E, e->a, scope);
    b = pl_eval_expr(E, e->b, scope);
    if (a.k == V_FIELD || b.k == V_FIELD) return pl_field_binop(E, op, a, b, e->line, e->col);
    switch (op) {
    case TK_EQ: return vbool(values_equal(E, a, b, e->line, e->col));
    case TK_NE: return vbool(!values_equal(E, a, b, e->line, e->col));
    case TK_LT: case TK_GT: case TK_LE: case TK_GE: {
        double x, y;
        if (a.k != V_NUM || b.k != V_NUM)
            eerr(E, e->line, e->col, "only numbers can be ordered (found %s and %s)", pl_vkind_name(a.k), pl_vkind_name(b.k));
        x = a.u.n;
        y = b.u.n;
        return vbool(op == TK_LT ? x < y : op == TK_GT ? x > y : op == TK_LE ? x <= y : x >= y);
    }
    default: break;
    }
    /* arithmetic: numbers, or element-wise on numeric lists (with a number broadcast) */
    if (a.k == V_NUM && b.k == V_NUM) return vnum(arith(E, op, a.u.n, b.u.n, e->line, e->col));
    if (op == TK_PLUS && a.k == V_STR && b.k == V_STR) {
        value v;
        v.k = V_STR;
        v.u.s = pl_sprintf(E->A, "%s%s", a.u.s, b.u.s);
        return v;
    }
    if ((is_numlist(a) || a.k == V_NUM) && (is_numlist(b) || b.k == V_NUM)) {
        int n = a.k == V_LIST ? a.u.l->n : b.u.l->n, i;
        value r;
        if (a.k == V_LIST && b.k == V_LIST && a.u.l->n != b.u.l->n)
            eerr(E, e->line, e->col, "lists of different lengths (%d and %d)", a.u.l->n, b.u.l->n);
        if (op == TK_PCT) eerr(E, e->line, e->col, "%% works on numbers only");
        if (a.k == V_NUM && (op == TK_SLASH)) eerr(E, e->line, e->col, "can't divide a number by a list");
        r = vlist_of(E->A, n);
        for (i = 0; i < n; i++) {
            double x = a.k == V_LIST ? a.u.l->items[i].u.n : a.u.n;
            double y = b.k == V_LIST ? b.u.l->items[i].u.n : b.u.n;
            r.u.l->items[i] = vnum(arith(E, op, x, y, e->line, e->col));
        }
        return r;
    }
    eerr(E, e->line, e->col, "can't apply this operator to a %s and a %s", pl_vkind_name(a.k), pl_vkind_name(b.k));
}

value pl_call(pl_eval *E, value fn, const value *args, int nargs, int line, int col) {
    if (fn.k == V_BUILTIN) return call_builtin(E, fn.u.builtin, args, nargs, line, col);
    if (fn.k == V_METHOD) return call_method(E, fn, args, nargs, line, col);
    if (fn.k == V_FUNC) {
        lambda *L = fn.u.fn;
        env *frame;
        value r;
        if (nargs != L->nparams)
            eerr(E, line, col, "this function takes %d argument%s, not %d", L->nparams, L->nparams == 1 ? "" : "s", nargs);
        if (++E->depth > 200) eerr(E, line, col, "functions nested too deeply");
        frame = PL_NEW(E->A, env, 1);
        frame->parent = L->env;
        frame->n = nargs;
        frame->names = L->params;
        frame->vals = PL_NEW(E->A, value, nargs + 1);
        memcpy(frame->vals, args, sizeof(value) * (size_t)nargs);
        r = pl_eval_expr(E, L->body, frame);
        E->depth--;
        return r;
    }
    eerr(E, line, col, "a %s can't be called", pl_vkind_name(fn.k));
}

value pl_eval_expr(pl_eval *E, const expr *e, env *scope) {
    switch (e->k) {
    case E_NUM: return vnum(e->num);
    case E_BOOL: return vbool(e->num != 0);
    case E_STR: {
        value v;
        v.k = V_STR;
        v.u.s = e->str;
        return v;
    }
    case E_NAME: return lookup(E, scope, e->str, e->line, e->col);
    case E_LIST: {
        value v = vlist_of(E->A, e->n);
        int i;
        for (i = 0; i < e->n; i++) v.u.l->items[i] = pl_eval_expr(E, e->items[i], scope);
        return v;
    }
    case E_REC: {
        value v;
        int i;
        v.k = V_REC;
        v.u.r = PL_NEW(E->A, vrec, 1);
        v.u.r->n = e->n;
        v.u.r->keys = e->keys;
        v.u.r->vals = PL_NEW(E->A, value, e->n + 1);
        for (i = 0; i < e->n; i++) v.u.r->vals[i] = pl_eval_expr(E, e->items[i], scope);
        return v;
    }
    case E_MEMBER: {
        value obj = pl_eval_expr(E, e->a, scope);
        if (obj.k == V_ELEM) return elem_member(E, obj, e->str, e->line, e->col);
        if (obj.k == V_FIELD) return pl_field_member(E, obj, e->str, e->line, e->col);
        if (obj.k == V_REC) {
            int i;
            for (i = 0; i < obj.u.r->n; i++)
                if (!strcmp(obj.u.r->keys[i], e->str)) return obj.u.r->vals[i];
            eerr(E, e->line, e->col, "the record has no field '%s'", e->str);
        }
        if (obj.k == V_LIST && is_numlist(obj) && obj.u.l->n >= 2 && obj.u.l->n <= 3 && e->str[0] && !e->str[1]) {
            int i = e->str[0] == 'x' ? 0 : e->str[0] == 'y' ? 1 : e->str[0] == 'z' ? 2 : -1;
            if (i >= 0 && i < obj.u.l->n) return obj.u.l->items[i];
        }
        eerr(E, e->line, e->col, "a %s has no field '%s'", pl_vkind_name(obj.k), e->str);
    }
    case E_INDEX: {
        value obj = pl_eval_expr(E, e->a, scope);
        value ix = pl_eval_expr(E, e->b, scope);
        double i;
        if (obj.k != V_LIST) eerr(E, e->line, e->col, "only lists can be indexed, not a %s", pl_vkind_name(obj.k));
        i = need_num(E, ix, e->b->line, e->b->col, "the index");
        if (i != dm_floor(i) || i < 0 || i >= obj.u.l->n)
            eerr(E, e->b->line, e->b->col, "index %g is outside the list (0..%d)", i, obj.u.l->n - 1);
        return obj.u.l->items[(int)i];
    }
    case E_CALL: {
        value fn, args[64];
        int i;
        if (E->mat) {
            value r;
            if (pl_mat_call(E, e, scope, &r)) return r;
        }
        fn = pl_eval_expr(E, e->a, scope);
        if (e->n > 64) eerr(E, e->line, e->col, "too many arguments");
        if (e->keys)
            for (i = 0; i < e->n; i++)
                if (e->keys[i]) eerr(E, e->items[i]->line, e->items[i]->col, "this function takes no named argument '%s'", e->keys[i]);
        for (i = 0; i < e->n; i++) args[i] = pl_eval_expr(E, e->items[i], scope);
        return pl_call(E, fn, args, e->n, e->line, e->col);
    }
    case E_UNARY: {
        value a = pl_eval_expr(E, e->a, scope);
        if (e->op == TK_NOT) {
            if (a.k != V_BOOL) eerr(E, e->line, e->col, "`not` needs true/false, not a %s", pl_vkind_name(a.k));
            return vbool(!a.u.b);
        }
        if (a.k == V_NUM) return vnum(e->op == TK_MINUS ? finite_or_fail(E, -a.u.n, e->line, e->col) : a.u.n);
        if (a.k == V_FIELD) return e->op == TK_MINUS ? pl_field_neg(E, a, e->line, e->col) : a;
        if (is_numlist(a)) {
            value r = vlist_of(E->A, a.u.l->n);
            int i;
            for (i = 0; i < a.u.l->n; i++) r.u.l->items[i] = vnum(e->op == TK_MINUS ? finite_or_fail(E, -a.u.l->items[i].u.n, e->line, e->col) : a.u.l->items[i].u.n);
            return r;
        }
        eerr(E, e->line, e->col, "can't negate a %s", pl_vkind_name(a.k));
    }
    case E_BINARY: return eval_binary(E, e, scope);
    case E_LAMBDA: {
        value v;
        v.k = V_FUNC;
        v.u.fn = PL_NEW(E->A, lambda, 1);
        v.u.fn->nparams = e->n;
        v.u.fn->params = e->keys;
        v.u.fn->body = e->a;
        v.u.fn->env = scope;
        return v;
    }
    }
    eerr(E, e->line, e->col, "internal: bad expression");
}

void pl_eval_error(pl_eval *E, int line, int col, const char *code, const char *fmt, ...) {
    va_list ap;
    E->err_code = code ? code : E->err_code ? E->err_code : "type";
    va_start(ap, fmt);
    vsnprintf(E->err, 1024, fmt, ap);
    va_end(ap);
    E->err_line = line;
    E->err_col = col;
    longjmp(*E->jb, 1);
}

int pl_eval_guarded(pl_eval *E, const expr *e, env *scope, value *out) {
    jmp_buf jb;
    E->jb = &jb;
    E->err_code = NULL;
    if (setjmp(jb) != 0) return 0;
    *out = pl_eval_expr(E, e, scope);
    return 1;
}

/* Run a one-argument predicate on an element; the answer must be a boolean. */
static int truthy(pl_eval *E, value fn, value item, int line, int col) {
    value r = pl_call(E, fn, &item, 1, line, col);
    if (r.k != V_BOOL) eerr(E, line, col, "the predicate must give true or false, not a %s", pl_vkind_name(r.k));
    return r.u.b;
}

int pl_truthy_pred(pl_eval *E, value fn, int kind, int idx, int line, int col) {
    value el;
    el.k = V_ELEM;
    el.u.el.kind = kind;
    el.u.el.idx = idx;
    return truthy(E, fn, el, line, col);
}

int pl_truthy_texel(pl_eval *E, value fn, double u, double v, int line, int col) {
    value p = vlist_of(E->A, 2);
    p.u.l->items[0] = vnum(u);
    p.u.l->items[1] = vnum(v);
    return truthy(E, fn, p, line, col);
}

void pl_value_str(value v, char *buf, size_t n) {
    switch (v.k) {
    case V_NUM: dm_format(v.u.n, buf); break;
    case V_BOOL: snprintf(buf, n, "%s", v.u.b ? "true" : "false"); break;
    case V_STR: snprintf(buf, n, "'%s'", v.u.s); break;
    default: snprintf(buf, n, "<%s>", pl_vkind_name(v.k)); break;
    }
}

/* ------------------------------------------------------------------ directions, accessors */

int pl_parse_dir(const char *s, v3 *out) {
    double sign = 1;
    if (*s == '+') s++;
    else if (*s == '-') {
        sign = -1;
        s++;
    }
    if (!s[0] || s[1]) return 0;
    if (*s == 'x') *out = V3(sign, 0, 0);
    else if (*s == 'y') *out = V3(0, sign, 0);
    else if (*s == 'z') *out = V3(0, 0, sign);
    else return 0;
    return 1;
}

double av_num(const value *v) { return v->u.n; }

int av_is_list(const value *v) { return v->k == V_LIST; }

v3 av_vec3(const value *v) {
    return V3(v->u.l->items[0].u.n, v->u.l->items[1].u.n, v->u.l->items[2].u.n);
}

v3 av_dir(const value *v) {
    v3 d;
    if (v->k == V_STR && pl_parse_dir(v->u.s, &d)) return d;
    return v3_norm(av_vec3(v));
}

int av_axis(const value *v) {
    const char *s = v->u.s;
    if (*s == '+' || *s == '-') s++;
    return *s == 'x' ? 0 : *s == 'y' ? 1 : 2;
}

/* ------------------------------------------------------------------ binding */

static int is_vecn(value v, int n) { return v.k == V_LIST && v.u.l->n == n && is_numlist(v); }

static int is_int(value v) { return v.k == V_NUM && v.u.n == dm_floor(v.u.n) && v.u.n >= -2147483647.0 && v.u.n <= 2147483647.0; }

static int enum_has(const char *enums, const char *s) {
    size_t n = strlen(s);
    const char *p = enums;
    while (*p) {
        const char *bar = strchr(p, '|');
        size_t len = bar ? (size_t)(bar - p) : strlen(p);
        if (len == n && !memcmp(p, s, n)) return 1;
        if (!bar) break;
        p = bar + 1;
    }
    return 0;
}

static const char *type_desc(const pdef *pd) {
    switch (pd->type) {
    case T_NUM: return "a number";
    case T_INT: return "a whole number";
    case T_BOOL: return "true or false";
    case T_STR: return "a string";
    case T_ENUM: return NULL;
    case T_VEC2: return "a vector [u, v]";
    case T_VEC3: return "a vector [x, y, z]";
    case T_NUM_OR_VEC3: return "a number or a vector [x, y, z]";
    case T_NUM_OR_VEC2: return "a number or a vector [u, v]";
    case T_DIR: return "a direction ('+x', '-y', 'z', ...) or a vector [x, y, z]";
    case T_DIRS: return "a direction ('+x', '-y', 'z', ...), a vector [x, y, z] or a list of directions";
    case T_AXIS: return "an axis: 'x', 'y' or 'z'";
    case T_POINT_OR_CURSOR: return "a point [x, y, z] or 'cursor'";
    case T_POINTS: return "a point [x, y, z] or a list of points";
    case T_PRED: return "a predicate with one parameter, e.g. f => f.z > 0";
    case T_NUMS: return "a number or a list of numbers";
    case T_STRS: return "a string or a list of strings";
    case T_REC: return "a record { key: value, ... }";
    case T_INT_OR_VEC3: return "a positive whole number or a vector of three";
    case T_INT_OR_VEC2: return "a positive whole number or a vector of two";
    case T_RECT: return "a rectangle [x0, y0, x1, y1]";
    case T_VEC2S: return "a 2D point [x, y] or a list of them";
    case T_LINE: return "a line, a list of at least 2 points [[x, y, z], ...]";
    case T_LINES: return "a line, a list of at least 2 points [[x, y, z], ...], or a list of lines";
    case T_FACES: return "a list of faces, each a list of points [[[x, y, z], ...], ...]";
    case T_OUTLINES: return "a list of outlines, each a list of 2D points [[[x, y], ...], ...]";
    case T_OUTLINE_OR_LIST: return "an outline, a list of 2D points [[x, y], ...] or a rectangle [x0, y0, x1, y1], or a list of them";
    case T_RECTS: return "a rectangle [x0, y0, x1, y1] or a list of rectangles";
    case T_COLORS: return "a list of colors, each a number (a gray) or [r, g, b]";
    case T_PATH: return "a path, as a string literal";
    case T_PIVOT: return "a pivot: 'median', 'bounds', 'origin', 'individual', 'cursor' or a point [x, y, z]";
    case T_PAIRS: return "a list of pairs of tag names, e.g. [['arm', 'leg']]";
    default: return "a value";
    }
}

/* A rectangle [x0, y0, x1, y1] as the outline from its corner (x0, y0), along x first */
static value rect_outline(pl_arena *A, const value *r) {
    static const int cx[4] = {0, 2, 2, 0}, cy[4] = {1, 1, 3, 3};
    value o = vlist_of(A, 4);
    int k;
    for (k = 0; k < 4; k++) {
        o.u.l->items[k] = vlist_of(A, 2);
        o.u.l->items[k].u.l->items[0] = r[cx[k]];
        o.u.l->items[k].u.l->items[1] = r[cy[k]];
    }
    return o;
}

static int type_ok(const pdef *pd, value *v, pl_arena *A) {
    int i;
    switch (pd->type) {
    case T_ANY: return 1;
    case T_NUM: return v->k == V_NUM;
    case T_INT: return is_int(*v);
    case T_BOOL: return v->k == V_BOOL;
    case T_STR:
    case T_PATH: return v->k == V_STR;
    case T_ENUM: return v->k == V_STR && enum_has(pd->enums, v->u.s);
    case T_VEC2: return is_vecn(*v, 2);
    case T_VEC3: return is_vecn(*v, 3);
    case T_NUM_OR_VEC3: return v->k == V_NUM || is_vecn(*v, 3);
    case T_NUM_OR_VEC2: return v->k == V_NUM || is_vecn(*v, 2);
    case T_DIR: {
        v3 d;
        if (v->k == V_STR) return pl_parse_dir(v->u.s, &d);
        return is_vecn(*v, 3) && v3_len2(av_vec3(v)) > 0;
    }
    case T_DIRS: {
        const pdef one = {"", T_DIR, 0, 0};
        if (v->k == V_STR || is_vecn(*v, 3)) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
        }
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (!type_ok(&one, &v->u.l->items[i], A)) return 0;
        return 1;
    }
    case T_AXIS: return v->k == V_STR && (!strcmp(v->u.s, "x") || !strcmp(v->u.s, "y") || !strcmp(v->u.s, "z"));
    case T_POINT_OR_CURSOR: return is_vecn(*v, 3) || (v->k == V_STR && !strcmp(v->u.s, "cursor"));
    case T_POINTS:
        if (is_vecn(*v, 3)) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
            return 1;
        }
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (!is_vecn(v->u.l->items[i], 3)) return 0;
        return 1;
    case T_PRED: return v->k == V_FUNC && v->u.fn->nparams == 1;
    case T_NUMS:
        if (v->k == V_NUM) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
            return 1;
        }
        return is_numlist(*v) && v->u.l->n > 0;
    case T_STRS:
        if (v->k == V_STR) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
            return 1;
        }
        if (v->k != V_LIST) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (v->u.l->items[i].k != V_STR) return 0;
        return 1;
    case T_LINE:
        if (v->k != V_LIST || v->u.l->n < 2) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (!is_vecn(v->u.l->items[i], 3)) return 0;
        return 1;
    case T_LINES: {
        int j;
        if (v->k == V_LIST && v->u.l->n > 0 && is_vecn(v->u.l->items[0], 3)) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
        }
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++) {
            const value *o = &v->u.l->items[i];
            if (o->k != V_LIST || o->u.l->n < 2) return 0;
            for (j = 0; j < o->u.l->n; j++)
                if (!is_vecn(o->u.l->items[j], 3)) return 0;
        }
        return 1;
    }
    case T_REC: return v->k == V_REC;
    case T_INT_OR_VEC3:
        if (is_int(*v)) return v->u.n >= 1;
        if (!is_vecn(*v, 3)) return 0;
        for (i = 0; i < 3; i++)
            if (!is_int(v->u.l->items[i]) || v->u.l->items[i].u.n < 1) return 0;
        return 1;
    case T_RECT: return is_vecn(*v, 4);
    case T_VEC2S:
        if (is_vecn(*v, 2)) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
            return 1;
        }
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (!is_vecn(v->u.l->items[i], 2)) return 0;
        return 1;
    case T_RECTS:
        if (is_vecn(*v, 4)) {
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
            return 1;
        }
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (!is_vecn(v->u.l->items[i], 4)) return 0;
        return 1;
    case T_COLORS:
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++)
            if (v->u.l->items[i].k != V_NUM && !is_vecn(v->u.l->items[i], 3)) return 0;
        return 1;
    case T_OUTLINE_OR_LIST:
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        if (is_vecn(*v, 4) || is_vecn(v->u.l->items[0], 2)) { /* one outline: a list of one */
            value w = vlist_of(A, 1);
            w.u.l->items[0] = *v;
            *v = w;
        }
        {
            value w = vlist_of(A, v->u.l->n);
            for (i = 0; i < v->u.l->n; i++) {
                value o = v->u.l->items[i];
                w.u.l->items[i] = is_vecn(o, 4) ? rect_outline(A, o.u.l->items) : o;
            }
            *v = w;
        }
        /* fall through */
    case T_FACES:
    case T_OUTLINES:
        if (v->k != V_LIST || v->u.l->n == 0) return 0;
        for (i = 0; i < v->u.l->n; i++) {
            const value *o = &v->u.l->items[i];
            int j;
            if (o->k != V_LIST || o->u.l->n == 0) return 0;
            for (j = 0; j < o->u.l->n; j++)
                if (!is_vecn(o->u.l->items[j], pd->type == T_FACES ? 3 : 2)) return 0;
        }
        return 1;
    case T_INT_OR_VEC2:
        if (is_int(*v)) return v->u.n >= 1;
        if (!is_vecn(*v, 2)) return 0;
        for (i = 0; i < 2; i++)
            if (!is_int(v->u.l->items[i]) || v->u.l->items[i].u.n < 1) return 0;
        return 1;
    case T_PIVOT:
        if (is_vecn(*v, 3)) return 1;
        return v->k == V_STR && enum_has("median|bounds|origin|individual|cursor", v->u.s);
    case T_PAIRS:
        if (v->k != V_LIST) return 0;
        for (i = 0; i < v->u.l->n; i++) {
            value p = v->u.l->items[i];
            if (p.k != V_LIST || p.u.l->n != 2 || p.u.l->items[0].k != V_STR || p.u.l->items[1].k != V_STR) return 0;
        }
        return 1;
    }
    return 0;
}

static const char *suggest_param(const opdef *d, const char *name) {
    int i, best = 99;
    const char *out = NULL;
    for (i = 0; i < PL_MAX_PARAMS && d->params[i].name; i++) {
        const char *a = d->params[i].name;
        int la = (int)strlen(a), lb = (int)strlen(name), dd, x, y;
        int t[32][32];
        if (la > 30 || lb > 30) continue;
        for (x = 0; x <= la; x++) t[x][0] = x;
        for (y = 0; y <= lb; y++) t[0][y] = y;
        for (x = 1; x <= la; x++)
            for (y = 1; y <= lb; y++) {
                int c = t[x - 1][y - 1] + (a[x - 1] != name[y - 1]);
                if (t[x - 1][y] + 1 < c) c = t[x - 1][y] + 1;
                if (t[x][y - 1] + 1 < c) c = t[x][y - 1] + 1;
                t[x][y] = c;
            }
        dd = t[la][lb];
        if (dd < best) {
            best = dd;
            out = a;
        }
    }
    return best <= 2 ? out : NULL;
}

static void list_params(const opdef *d, char *buf, size_t n) {
    int i;
    size_t len = 0;
    buf[0] = 0;
    for (i = 0; i < PL_MAX_PARAMS && d->params[i].name; i++) {
        if (d->params[i].flags & P_POS) continue;
        len += (size_t)snprintf(buf + len, len < n ? n - len : 0, "%s%s", len ? ", " : "", d->params[i].name);
        if (len >= n) break;
    }
    if (!buf[0]) snprintf(buf, n, "none");
}

int op_param_index(const opdef *d, const char *name) {
    int i;
    for (i = 0; i < PL_MAX_PARAMS && d->params[i].name; i++)
        if (!strcmp(d->params[i].name, name)) return i;
    return -1;
}

static int is_reserved(const char *name) {
    return find_builtin(name) >= 0 || !strcmp(name, "PI") || !strcmp(name, "true") || !strcmp(name, "false") ||
           !strcmp(name, "let") || !strcmp(name, "plob3d");
}

/* Evaluate with errors caught: 1 and *out on success, 0 with E's error fields set on failure.
 * The setjmp lives here, away from the caller's loop counters. */
static int guarded_eval(pl_eval *E, const expr *e, env *scope, value *out) {
    jmp_buf jb;
    E->jb = &jb;
    E->err_code = NULL;
    if (setjmp(jb) != 0) return 0;
    *out = pl_eval_expr(E, e, scope);
    return 1;
}

/* Evaluate every `let` and every operation argument, and type-check the arguments. */
/* What is wrong with a path to another file (spec/files.md), or NULL. */
const char *pl_path_problem(const char *s) {
    const char *seg = s, *q;
    if (!*s) return "is empty";
    if (*s == '/') return "is absolute: paths are relative to the file";
    for (q = s;; q++) {
        if (*q == '\\') return "contains a backslash: separate directories with '/'";
        if (*q == ':') return "contains ':' (a drive letter or a URL): paths are relative to the file";
        if (*q == '#') return "contains '#', which is reserved";
        if ((unsigned char)*q < 32 && *q) return "contains a control character";
        if (*q == '/' || !*q) {
            size_t n = (size_t)(q - seg);
            if (n == 0) return "has an empty segment ('//' or a trailing '/')";
            if (n == 1 && seg[0] == '.') return "has a '.' segment";
            if (!*q) break;
            seg = q + 1;
        }
    }
    return NULL;
}

/* A path argument: a string literal that follows the path rules, recorded as a reference. */
static void bind_path(program *p, const stmt *s, const opdef *d, const arg *a, const char *path) {
    const char *why, *hash = strchr(path, '#');
    if (hash && !strcmp(d->name, "object") && a->e->k == E_STR) { /* import: 'file.plob#object' */
        if (!hash[1]) {
            prog_diag(p, PLOB_ERROR, "path", a->line, a->col, "'%s': name the object after '#', or leave the '#' out", path);
            return;
        }
        path = pl_strndup(&p->arena, path, (size_t)(hash - path));
    }
    if (a->e->k != E_STR) {
        prog_diag(p, PLOB_ERROR, "path", a->line, a->col, "%s's file must be written as a string literal, so the files a model uses are "
                  "known from its text", d->name);
        return;
    }
    if ((why = pl_path_problem(path)) != NULL) {
        prog_diag(p, PLOB_ERROR, "path", a->line, a->col, "the path '%s' %s", path, why);
        return;
    }
    PL_ARENA_RESERVE(&p->arena, plob_reference, p->refs, p->caprefs, p->nrefs + 1);
    p->refs[p->nrefs].kind = !strcmp(d->name, "material.define") ? PLOB_REF_MATERIAL
                           : !strcmp(d->name, "object") || !strcmp(d->name, "instance") || !strcmp(d->name, "material.import") ? PLOB_REF_MODEL
                                                                                                                      : PLOB_REF_IMAGE;
    p->refs[p->nrefs].path = path;
    p->refs[p->nrefs].line = a->line;
    p->refs[p->nrefs].step = s->step;
    p->nrefs++;
}

/* `param name = value, range: [lo, hi]` in a model: a number, true/false or a 3-list, evaluated
 * without names; an override from the referencing file replaces it (same kind). Bound as a global. */
static int bind_param(program *p, pl_eval *E, char *errbuf, stmt *s, env *g) {
    value v;
    pl_param *pa;
    int j, k;
    for (j = 0; j < g->n; j++)
        if (!strcmp(g->names[j], s->name)) {
            prog_diag(p, PLOB_ERROR, "redefined", s->line, s->col, "'%s' is already defined (names are constants)", s->name);
            return 0;
        }
    if (!guarded_eval(E, s->init, NULL, &v)) {
        prog_diag(p, PLOB_ERROR, E->err_code ? E->err_code : "type", E->err_line, E->err_col, "%s", errbuf);
        return 0;
    }
    PL_ARENA_RESERVE(&p->arena, pl_param, p->params, p->capparams, p->nparams + 1);
    pa = &p->params[p->nparams];
    memset(pa, 0, sizeof *pa);
    pa->name = s->name;
    pa->line = s->line;
    pa->is_switch = v.k == V_BOOL;
    if (v.k == V_NUM || v.k == V_BOOL) {
        pa->nc = 1;
        pa->v[0] = v.k == V_NUM ? v.u.n : v.u.b;
    } else if (v.k == V_LIST && v.u.l->n == 3 && v.u.l->items[0].k == V_NUM && v.u.l->items[1].k == V_NUM && v.u.l->items[2].k == V_NUM) {
        pa->nc = 3;
        for (k = 0; k < 3; k++) pa->v[k] = v.u.l->items[k].u.n;
    } else {
        prog_diag(p, PLOB_ERROR, "type", s->line, s->col, "a param is a number, true/false or [x, y, z], not a %s", pl_vkind_name(v.k));
        return 0;
    }
    for (j = 0; j < s->nargs; j++) {
        const arg *a = &s->args[j];
        value r;
        if (!a->name || strcmp(a->name, "range") != 0) {
            prog_diag(p, PLOB_ERROR, "unknown-option", a->line, a->col, "param has one option, range: [lo, hi]");
            continue;
        }
        if (!guarded_eval(E, a->e, NULL, &r) || r.k != V_LIST || r.u.l->n != 2 || r.u.l->items[0].k != V_NUM ||
            r.u.l->items[1].k != V_NUM || !(r.u.l->items[1].u.n > r.u.l->items[0].u.n) || pa->nc != 1 || pa->is_switch) {
            prog_diag(p, PLOB_ERROR, "arguments", a->line, a->col, "a number param's range is [lo, hi] with hi > lo");
            continue;
        }
        pa->has_range = 1;
        pa->range[0] = r.u.l->items[0].u.n;
        pa->range[1] = r.u.l->items[1].u.n;
    }
    for (j = 0; j < p->nover; j++) /* the referencing file's value */
        if (!strcmp(p->ov_names[j], s->name)) {
            if (p->ov_nc[j] != pa->nc)
                prog_diag(p, PLOB_ERROR, "arguments", s->line, s->col, "param '%s' is %s; the referencing file gives %d value%s", s->name,
                          pa->is_switch ? "true or false" : pa->nc == 3 ? "[x, y, z]" : "a number", p->ov_nc[j], p->ov_nc[j] == 1 ? "" : "s");
            else {
                for (k = 0; k < pa->nc; k++) pa->v[k] = pa->is_switch ? (p->ov_vals[3 * j + k] != 0) : p->ov_vals[3 * j + k];
                pa->overridden = 1;
            }
        }
    p->nparams++;
    /* the value, as a global */
    if (pa->nc == 1) {
        if (pa->is_switch) {
            v.k = V_BOOL;
            v.u.b = pa->v[0] != 0;
        } else {
            v.k = V_NUM;
            v.u.n = pa->v[0];
        }
    } else {
        v.k = V_LIST;
        v.u.l = PL_NEW(&p->arena, vlist, 1);
        v.u.l->n = 3;
        v.u.l->items = PL_NEW(&p->arena, value, 3);
        for (k = 0; k < 3; k++) {
            v.u.l->items[k].k = V_NUM;
            v.u.l->items[k].u.n = pa->v[k];
        }
    }
    {
        const char **nn = PL_NEW(&p->arena, const char *, g->n + 1);
        value *nv = PL_NEW(&p->arena, value, g->n + 1);
        if (g->n) {
            memcpy((void *)nn, g->names, sizeof(char *) * (size_t)g->n);
            memcpy(nv, g->vals, sizeof(value) * (size_t)g->n);
        }
        nn[g->n] = s->name;
        nv[g->n] = v;
        g->names = nn;
        g->vals = nv;
        g->n++;
    }
    return 1;
}

void pl_bind_program(program *p) {
    char errbuf[1024];
    pl_eval E;
    env *g = PL_NEW(&p->arena, env, 1);
    int cap = 0, i;
    int nops;
    const opdef *ops = ops_table(&nops);
    p->globals = g;
    memset(&E, 0, sizeof E);
    E.A = &p->arena;
    E.err = errbuf;
    for (i = 0; i < p->nstmts; i++) {
        stmt *s = p->stmts[i];
        if (s->k == S_PARAM) { /* a constant a referencing file may give another value */
            if (!bind_param(p, &E, errbuf, s, g)) continue;
            cap++;
            continue;
        }
        if (s->k == S_LET) {
            int j;
            value v;
            for (j = 0; j < g->n; j++)
                if (!strcmp(g->names[j], s->name)) break;
            if (j < g->n) {
                prog_diag(p, PLOB_ERROR, "redefined", s->line, s->col, "'%s' is already defined (names are constants)", s->name);
                continue;
            }
            if (is_reserved(s->name)) {
                prog_diag(p, PLOB_ERROR, "reserved", s->line, s->col, "'%s' is a built-in name", s->name);
                continue;
            }
            {
                /* a let sees only the names above it: evaluate in a snapshot of the scope */
                env *scope = PL_NEW(&p->arena, env, 1);
                scope->n = g->n;
                scope->names = g->names;
                scope->vals = g->vals;
                if (!guarded_eval(&E, s->init, scope, &v)) {
                    prog_diag(p, PLOB_ERROR, E.err_code ? E.err_code : "type", E.err_line, E.err_col, "%s", errbuf);
                    v.k = V_NONE;
                }
            }
            /* grow the global scope (arrays are copied so earlier snapshots stay valid) */
            {
                const char **nn = PL_NEW(&p->arena, const char *, g->n + 1);
                value *nv = PL_NEW(&p->arena, value, g->n + 1);
                if (g->n) {
                    memcpy((void *)nn, g->names, sizeof(char *) * (size_t)g->n);
                    memcpy(nv, g->vals, sizeof(value) * (size_t)g->n);
                }
                nn[g->n] = s->name;
                nv[g->n] = v;
                g->names = nn;
                g->vals = nv;
                g->n++;
                cap++;
            }
            continue;
        }
        /* operation */
        {
            const opdef *d = &ops[s->op];
            int npar = 0, nextpos = 0, j;
            char lst[512];
            while (npar < PL_MAX_PARAMS && d->params[npar].name) npar++;
            s->bound = PL_NEW(&p->arena, value, npar + 1);
            s->given = PL_NEW(&p->arena, uint8_t, npar + 1);
            for (j = 0; j < s->nargs; j++) {
                arg *a = &s->args[j];
                int pi;
                value v;
                if (a->name) {
                    pi = op_param_index(d, a->name);
                    if (pi < 0) {
                        const char *sug = suggest_param(d, a->name);
                        list_params(d, lst, sizeof lst);
                        if (sug)
                            prog_diag(p, PLOB_ERROR, "unknown-option", a->line, a->col, "%s has no option '%s'; did you mean '%s'?",
                                      d->name, a->name, sug);
                        else
                            prog_diag(p, PLOB_ERROR, "unknown-option", a->line, a->col, "%s has no option '%s' (options: %s)",
                                      d->name, a->name, lst);
                        continue;
                    }
                } else {
                    while (nextpos < npar && (!(d->params[nextpos].flags & P_POS) || s->given[nextpos])) nextpos++;
                    if (nextpos >= npar || !(d->params[nextpos].flags & P_POS)) {
                        int npos = 0;
                        for (pi = 0; pi < npar; pi++) npos += (d->params[pi].flags & P_POS) != 0;
                        prog_diag(p, PLOB_ERROR, "arguments", a->line, a->col, "%s takes %d positional argument%s", d->name, npos,
                                  npos == 1 ? "" : "s");
                        continue;
                    }
                    pi = nextpos++;
                }
                if (s->given[pi]) {
                    prog_diag(p, PLOB_ERROR, "arguments", a->line, a->col, "'%s' given twice", d->params[pi].name);
                    continue;
                }
                if (!guarded_eval(&E, a->e, p->globals, &v)) {
                    prog_diag(p, PLOB_ERROR, E.err_code ? E.err_code : "type", E.err_line, E.err_col, "%s", errbuf);
                    continue;
                }
                if (!type_ok(&d->params[pi], &v, &p->arena)) {
                    char vb[64];
                    pl_value_str(v, vb, sizeof vb);
                    if (d->params[pi].type == T_ENUM) {
                        char opts[256];
                        size_t k, o = 0;
                        for (k = 0; d->params[pi].enums[k] && o + 4 < sizeof opts; k++) {
                            if (d->params[pi].enums[k] == '|') {
                                opts[o++] = '\'';
                                opts[o++] = ',';
                                opts[o++] = ' ';
                                opts[o++] = '\'';
                            } else opts[o++] = d->params[pi].enums[k];
                        }
                        opts[o] = 0;
                        prog_diag(p, PLOB_ERROR, "type", a->line, a->col, "%s's '%s' is one of '%s', not %s", d->name,
                                  d->params[pi].name, opts, vb);
                    } else {
                        prog_diag(p, PLOB_ERROR, "type", a->line, a->col, "%s's '%s' must be %s, not %s", d->name,
                                  d->params[pi].name, type_desc(&d->params[pi]), v.k == V_NUM || v.k == V_STR || v.k == V_BOOL ? vb : pl_vkind_name(v.k));
                    }
                    continue;
                }
                s->bound[pi] = v;
                s->given[pi] = 1;
                if (d->params[pi].type == T_PATH) bind_path(p, s, d, a, v.u.s);
            }
            for (j = 0; j < npar; j++)
                if ((d->params[j].flags & P_REQ) && !s->given[j]) {
                    prog_diag(p, PLOB_ERROR, "missing-option", s->line, s->col, "%s needs '%s'", d->name, d->params[j].name);
                }
        }
    }
    {   /* every value the referencing file gives must name a param */
        int j, k;
        for (j = 0; j < p->nover; j++) {
            for (k = 0; k < p->nparams && strcmp(p->params[k].name, p->ov_names[j]); k++) {
            }
            if (k == p->nparams) {
                char names[300];
                size_t len = 0;
                names[0] = 0;
                for (k = 0; k < p->nparams && len < sizeof names - 40; k++)
                    len += (size_t)snprintf(names + len, sizeof names - len, "%s%s", k ? ", " : "", p->params[k].name);
                prog_diag(p, PLOB_ERROR, "arguments", 1, 1, "this file has no param '%s' (it has: %s)", p->ov_names[j], len ? names : "none");
            }
        }
    }
    (void)cap;
}
