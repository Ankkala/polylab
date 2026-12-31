/* Models that use other models (spec/operations.md: `object ..., import:` and `instance`). A
 * referenced model runs once per run for each file and set of params: the reference cache is
 * the root run's own, or the caller's, shared by its roots (plob_run_refs), and the runs a root
 * starts use it too, which also lets it see cycles. An
 * import copies the referenced geometry in; an instance is an object that places the model with a
 * 3x4 transform, which transform operations compose onto. */
#include "internal.h"
#include "ops.h"
#include "topo.h"

#include <stdio.h>
#include <stdlib.h>

#define PL_MAX_REF_DEPTH 16

typedef struct pl_refentry {
    char *key;            /* id, then the params */
    plob_program *prog;
    plob_result *res;
} pl_refentry;

struct plob_refs {
    int n, cap;
    pl_refentry *e;
    const char *stack[PL_MAX_REF_DEPTH + 1]; /* the files being run, the root first */
    int depth;
    char version[16];     /* one model version per run */
};

plob_refs *plob_refs_new(void) {
    plob_refs *rc = (plob_refs *)pl_realloc(NULL, sizeof *rc);
    memset(rc, 0, sizeof *rc);
    return rc;
}

plob_refs *pl_refs_begin(plob_refs *rc, const program *root) {
    if (rc->n && strcmp(rc->version, root->version) != 0) return NULL;
    snprintf(rc->version, sizeof rc->version, "%s", root->version);
    rc->stack[0] = root->filename;
    rc->depth = 1;
    return rc;
}

void plob_refs_free(plob_refs *rc) {
    int i;
    if (!rc) return;
    for (i = rc->n - 1; i >= 0; i--) { /* results before the programs they point into */
        plob_result_free(rc->e[i].res);
        plob_program_free(rc->e[i].prog);
        pl_free(rc->e[i].key);
    }
    pl_free(rc->e);
    pl_free(rc);
}

void pl_object_identity(double *xf) {
    int i;
    for (i = 0; i < 12; i++) xf[i] = 0;
    xf[0] = xf[5] = xf[10] = 1;
}

/* ------------------------------------------------------------------ running a referenced model */

/* `params: { name: value }`: sorted by name (strcmp); numbers and switches have 1 value, [x, y, z] 3. */
static int ref_params(pl_ctx *c, const char **names, int *nc, double *vals) {
    const value *pv = opt(c, "params");
    int n = pv ? pv->u.r->n : 0, i, j, k;
    for (i = 0; i < n; i++) {
        const char *key = pv->u.r->keys[i];
        const value *v = &pv->u.r->vals[i];
        double x[3] = {0, 0, 0};
        int m = 0;
        if (v->k == V_NUM) x[0] = v->u.n, m = 1;
        else if (v->k == V_BOOL) x[0] = v->u.b ? 1 : 0, m = 1;
        else if (v->k == V_LIST && v->u.l->n == 3) {
            for (k = 0; k < 3 && v->u.l->items[k].k == V_NUM; k++) x[k] = v->u.l->items[k].u.n;
            if (k == 3) m = 3;
        }
        if (!m) pl_fail(c, "arguments", "params: '%s' is a number, true/false or [x, y, z]", key);
        for (j = i; j > 0 && strcmp(names[j - 1], key) > 0; j--) {
            names[j] = names[j - 1];
            nc[j] = nc[j - 1];
            memcpy(&vals[3 * j], &vals[3 * (j - 1)], 3 * sizeof(double));
        }
        names[j] = key;
        nc[j] = m;
        memcpy(&vals[3 * j], x, 3 * sizeof(double));
    }
    return n;
}

/* The first error of a program or result, for the referencing step's message. */
static const plob_diag *first_error(const plob_diag *d, int n) {
    int i;
    for (i = 0; i < n; i++)
        if (d[i].severity == PLOB_ERROR) return &d[i];
    return NULL;
}

/* The result of the model at `path` (relative to this file) with these params: run now, or from
 * the cache. *idout gets the host's id for it. Fails the step on any problem. */
static plob_result *ref_model(pl_ctx *c, const char *path, int np, const char *const *pn, const int *pnc, const double *pv,
                              const char **idout) {
    plob_result *r = pl_ctx_result(c), *res;
    plob_refs *rc = c->refs;
    uint8_t *data;
    size_t size, klen;
    char id[1024], err[600], *key;
    plob_program *pp;
    const program *prog;
    const plob_diag *d;
    int i, k;
    err[0] = 0;
    if (!pl_result_resolve(r, NULL, path, id, sizeof id, err, sizeof err)) pl_fail(c, "unresolved", "model '%s': %s", path, err);
    klen = strlen(id) + 2;
    for (i = 0; i < np; i++) klen += strlen(pn[i]) + 80;
    key = (char *)pl_realloc(NULL, klen);
    k = snprintf(key, klen, "%s\x1f", id);
    for (i = 0; i < np; i++) {
        int j;
        k += snprintf(key + k, klen - (size_t)k, "%s=", pn[i]);
        for (j = 0; j < pnc[i]; j++) k += snprintf(key + k, klen - (size_t)k, "%.17g;", pv[3 * i + j]);
    }
    for (i = 0; i < rc->n; i++)
        if (!strcmp(rc->e[i].key, key)) {
            pl_free(key);
            *idout = pl_program_of(rc->e[i].prog)->filename;
            return rc->e[i].res;
        }
    for (i = 0; i < rc->depth; i++)
        if (!strcmp(rc->stack[i], id)) {
            pl_free(key);
            pl_fail(c, "cycle", "'%s' uses itself: the models it references lead back to it", path);
        }
    if (rc->depth >= PL_MAX_REF_DEPTH) {
        pl_free(key);
        pl_fail(c, "depth", "'%s': models reference models more than %d deep", path, PL_MAX_REF_DEPTH);
    }
    if (!pl_result_fetch(r, NULL, path, &data, &size, NULL, 0, err, sizeof err)) {
        pl_free(key);
        pl_fail(c, "unresolved", "model '%s': %s", path, err);
    }
    pp = pl_load_with((const char *)data, size, id, np, pn, pnc, pv);
    pl_free(data);
    prog = pl_program_of(pp);
    if ((d = first_error(prog->diags, prog->ndiags)) != NULL || strcmp(prog->version, rc->version) != 0) {
        char msg[700];
        if (d) snprintf(msg, sizeof msg, "model '%s', line %d: [%s] %s", path, d->line, d->code, d->message);
        else snprintf(msg, sizeof msg, "model '%s' is plob3d %s, but this run's models are plob3d %s: one version per run", path, prog->version, rc->version);
        const char *code = d && strcmp(d->code, "version") != 0 ? "reference" : "version";
        pl_free(key);
        plob_program_free(pp);
        pl_fail(c, code, "%s", msg);
    }
    rc->stack[rc->depth++] = prog->filename;
    res = pl_run_nested(pp, pl_result_host(r), rc);
    rc->depth--;
    d = plob_result_diag_count(res) ? first_error(plob_result_diag(res, 0), plob_result_diag_count(res)) : NULL;
    if (d || !plob_result_ok(res)) {
        char msg[700], code[32];
        snprintf(msg, sizeof msg, "model '%s', line %d: [%s] %s", path, d ? d->line : 0, d ? d->code : "error", d ? d->message : "it has errors");
        snprintf(code, sizeof code, "%s", d && (!strcmp(d->code, "cycle") || !strcmp(d->code, "depth")) ? d->code : "reference");
        pl_free(key);
        plob_result_free(res);
        plob_program_free(pp);
        pl_fail(c, code, "%s", msg);
    }
    PL_RESERVE(pl_refentry, rc->e, rc->cap, rc->n + 1);
    rc->e[rc->n].key = key;
    rc->e[rc->n].prog = pp;
    rc->e[rc->n].res = res;
    rc->n++;
    *idout = prog->filename;
    return res;
}

/* The placement `at:`, `rotate:` (degrees, X then Y then Z), `scale:` as a 3x4 matrix: R·diag(s), then
 * the translation. */
static void placement(pl_ctx *c, double *xf, v3 *at, m3 *R, v3 *s) {
    int i, j;
    *at = opt_vec3(c, "at", V3(0, 0, 0));
    *R = opt(c, "rotate") ? m3_euler_xyz(opt_vec3(c, "rotate", V3(0, 0, 0))) : m3_identity();
    *s = opt_num_or_vec(c, "scale", V3(1, 1, 1));
    if (s->x == 0 || s->y == 0 || s->z == 0) pl_fail(c, "arguments", "scale: can't be zero along an axis");
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) xf[4 * i + j] = R->m[i][j] * v3_comp(*s, j);
        xf[4 * i + 3] = v3_comp(*at, i);
    }
}

static v3 xf_point(const double *M, v3 p) {
    return V3(M[0] * p.x + M[1] * p.y + M[2] * p.z + M[3], M[4] * p.x + M[5] * p.y + M[6] * p.z + M[7],
              M[8] * p.x + M[9] * p.y + M[10] * p.z + M[11]);
}

/* A · B for 3x4 transforms (B applied first). */
static void xf_mul(const double *A, const double *B, double *out) {
    double o[12];
    int i, j;
    for (i = 0; i < 3; i++) {
        for (j = 0; j < 3; j++) o[4 * i + j] = A[4 * i] * B[j] + A[4 * i + 1] * B[4 + j] + A[4 * i + 2] * B[8 + j];
        o[4 * i + 3] = A[4 * i] * B[3] + A[4 * i + 1] * B[7] + A[4 * i + 2] * B[11] + A[4 * i + 3];
    }
    memcpy(out, o, sizeof o);
}

static double xf_det(const double *x) { return x[0] * (x[5] * x[10] - x[6] * x[9]) - x[1] * (x[4] * x[10] - x[6] * x[8]) + x[2] * (x[4] * x[9] - x[5] * x[8]); }

/* ------------------------------------------------------------------ instances */

void op_instance(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", ""), *path = opt_str(c, "of", ""), *id;
    const value *pv = opt(c, "params");
    int n = pv ? pv->u.r->n : 0, i, obj;
    const char **pn = PL_NEW(&c->keep, const char *, n + 1);
    int *pnc = PL_NEW(&c->keep, int, n + 1);
    double *pvals = PL_NEW(&c->keep, double, 3 * n + 1);
    plob_result *res;
    pl_object *o;
    v3 at, s;
    m3 R;
    double xf[12];
    for (i = 0; i < c->nobjs; i++)
        if (!strcmp(c->objs[i].name, name)) pl_fail(c, "redefined", "object '%s' already exists", name);
    n = ref_params(c, pn, pnc, pvals);
    placement(c, xf, &at, &R, &s);
    res = ref_model(c, path, n, pn, pnc, pvals, &id);
    obj = pl_add_object(c, name);
    o = &c->objs[obj];
    o->kind = PL_OBJ_INSTANCE;
    memcpy(o->xf, xf, sizeof xf);
    o->ref_path = path;
    o->ref_id = id;
    o->nparams = n;
    o->pnames = pn;
    o->pncomp = pnc;
    o->pvals = pvals;
    o->ref = res;
    pl_switch_object(c, obj);
}

int pl_instance_allows(const char *op) {
    static const char *const ok[] = {"object", "instance", "move", "rotate", "scale", "moveTo", "marker", "cursorTo", "material.define", "material.import",
                                     "texture", "symmetry", "seed", "expect", "allow", "select.none", NULL};
    int i;
    for (i = 0; ok[i]; i++)
        if (!strcmp(ok[i], op)) return 1;
    return 0;
}

/* The bounds of a model's exported geometry under a transform, instances within it included. */
static void model_bounds(const plob_result *r, const double *M, v3 *lo, v3 *hi, int *any) {
    const pl_ctx *rc = pl_result_ctx((plob_result *)r);
    int k, i;
    for (k = 0; k < rc->nobjs; k++) {
        const pl_object *o = &rc->objs[k];
        if (!o->exported) continue;
        if (o->kind == PL_OBJ_INSTANCE) {
            double C[12];
            xf_mul(M, o->xf, C);
            model_bounds(o->ref, C, lo, hi, any);
            continue;
        }
        {
            const mesh *m = pl_object_mesh(rc, k);
            for (i = 0; i < m->nv; i++) {
                v3 p = xf_point(M, m->co[i]);
                if (!*any) *lo = *hi = p;
                *lo = V3(dm_min(lo->x, p.x), dm_min(lo->y, p.y), dm_min(lo->z, p.z));
                *hi = V3(dm_max(hi->x, p.x), dm_max(hi->y, p.y), dm_max(hi->z, p.z));
                *any = 1;
            }
        }
    }
}

/* An instance's pivot: 'origin', 'cursor', a point, 'median' (its own origin) or 'bounds'. */
static v3 instance_pivot(pl_ctx *c, const pl_object *o, const value *pv, const char *dflt) {
    const char *s = pv ? (pv->k == V_STR ? pv->u.s : NULL) : dflt;
    if (pv && pv->k != V_STR) return av_vec3(pv);
    if (!strcmp(s, "origin")) return V3(0, 0, 0);
    if (!strcmp(s, "cursor")) return c->cursor;
    if (!strcmp(s, "median")) return V3(o->xf[3], o->xf[7], o->xf[11]);
    if (!strcmp(s, "bounds")) {
        v3 lo = V3(0, 0, 0), hi = V3(0, 0, 0);
        int any = 0;
        model_bounds(o->ref, o->xf, &lo, &hi, &any);
        return any ? v3_mid(lo, hi) : V3(o->xf[3], o->xf[7], o->xf[11]);
    }
    pl_fail(c, "instance", "pivot '%s' doesn't apply to an instance (it moves as a whole): use 'median', 'bounds', 'origin', 'cursor' or a point", s);
}

/* move, rotate, scale and moveTo on an instance: compose onto its transform, M' = T · M about the
 * pivot (spec/operations.md). 1 when the operation was one of them. */
int pl_instance_transform(pl_ctx *c, const char *op) {
    pl_object *o = &c->objs[c->curobj];
    double *x = o->xf;
    int i, j;
    if (strcmp(op, "move") && strcmp(op, "rotate") && strcmp(op, "scale") && strcmp(op, "moveTo")) return 0;
    if ((!strcmp(op, "move") || !strcmp(op, "rotate") || !strcmp(op, "scale")) && opt(c, "falloff"))
        pl_fail(c, "instance", "falloff: bends geometry; an instance moves as a whole");
    if ((!strcmp(op, "move") || !strcmp(op, "moveTo")) && opt(c, "near")) pl_fail(c, "instance", "near: picks vertices; an instance moves as a whole");
    if (!strcmp(op, "move")) {
        v3 d = opt_axes(c, "move", "offset", 0);
        x[3] = x[3] + d.x;
        x[7] = x[7] + d.y;
        x[11] = x[11] + d.z;
    } else if (!strcmp(op, "moveTo")) {
        const value *tv = opt(c, "target");
        v3 target, pv;
        target = tv->k == V_STR ? c->cursor : av_vec3(tv);
        pv = instance_pivot(c, o, opt(c, "pivot"), "median");
        x[3] = x[3] + (target.x - pv.x);
        x[7] = x[7] + (target.y - pv.y);
        x[11] = x[11] + (target.z - pv.z);
    } else if (!strcmp(op, "scale")) {
        v3 s = opt_axes(c, "scale", "factor", 1), pv = instance_pivot(c, o, opt(c, "pivot"), "median");
        if (s.x == 0 || s.y == 0 || s.z == 0) pl_fail(c, "arguments", "an instance can't be scaled to zero");
        for (i = 0; i < 3; i++) {
            double si = v3_comp(s, i), p = v3_comp(pv, i);
            for (j = 0; j < 3; j++) x[4 * i + j] = si * x[4 * i + j];
            x[4 * i + 3] = p + si * (x[4 * i + 3] - p);
        }
    } else {
        m3 R = pl_rotation(c);
        v3 pv = instance_pivot(c, o, opt(c, "pivot"), "median");
        double T[12], C[12];
        for (i = 0; i < 3; i++) { /* T(pv) · R · T(-pv) */
            for (j = 0; j < 3; j++) T[4 * i + j] = R.m[i][j];
            T[4 * i + 3] = v3_comp(pv, i) - (R.m[i][0] * pv.x + R.m[i][1] * pv.y + R.m[i][2] * pv.z);
        }
        xf_mul(T, x, C);
        memcpy(x, C, sizeof C);
    }
    return 1;
}

/* ------------------------------------------------------------------ imports */

typedef struct import_ctx {
    pl_ctx *c;
    const char *path;      /* the import's path as written */
    const pl_ctx *rc;      /* the referenced run */
    const char *rid;       /* its file's id */
    const char *prefix;
    int *matmap, *texmap, *tagmap;
} import_ctx;

static int same_v3(v3 a, v3 b) { return a.x == b.x && a.y == b.y && a.z == b.z; }

static const char *prefixed(pl_ctx *c, const char *prefix, const char *name) {
    return prefix[0] ? pl_sprintf(&c->keep, "%s%s", prefix, name) : name;
}

/* The referenced run's texture t in this run (by name, prefixed): copied with its origin, or an
 * identical one already here. */
static int import_texture(import_ctx *I, int t) {
    pl_ctx *c = I->c;
    const pl_texture *src = &I->rc->textures[t];
    const char *name = prefixed(c, I->prefix, src->name), *origin = src->origin ? src->origin : I->rid;
    int k;
    if (I->texmap[t] >= 0) return I->texmap[t];
    k = pl_texture_find(c, name);
    if (k >= 0) {
        const pl_texture *d = &c->textures[k];
        if (!((d->file ? src->file && !strcmp(d->file, src->file) : !src->file) && d->w == src->w && d->h == src->h && d->tile[0] == src->tile[0] &&
              d->tile[1] == src->tile[1] && d->baked == src->baked && d->linear == src->linear && d->key == src->key && d->origin &&
              !strcmp(d->origin, origin)))
            pl_fail(c, "redefined", "texture '%s' is already declared here; prefix: renames an import's materials and textures", name);
        return I->texmap[t] = k;
    }
    PL_ARENA_RESERVE(&c->keep, pl_texture, c->textures, c->captextures, c->ntextures + 1);
    c->textures[c->ntextures] = *src;
    c->textures[c->ntextures].name = name;
    c->textures[c->ntextures].origin = pl_strndup(&c->keep, origin, strlen(origin));
    c->textures[c->ntextures].origin_name = src->origin_name ? src->origin_name : src->name;
    c->textures[c->ntextures].origin_path = I->path;
    return I->texmap[t] = c->ntextures++;
}

/* The referenced run's material mt in this run: by name (prefixed); a definition comes along,
 * and must equal one already made here. */
static int import_material(import_ctx *I, int mt) {
    pl_ctx *c = I->c;
    const matdef *src = &I->rc->matdefs[mt];
    const char *name = prefixed(c, src->defined ? I->prefix : "", I->rc->mats[mt]);
    matdef def;
    int k, i;
    if (I->matmap[mt] >= 0) return I->matmap[mt];
    k = pl_material(c, name);
    if (!src->defined) return I->matmap[mt] = k;
    def = *src;
    def.texture = src->texture >= 0 ? import_texture(I, src->texture) : -1;
    if (src->anim == PLOB_ANIM_FRAMES) { /* the frames' textures, in this run */
        def.frames = PL_NEW(&c->keep, plob_uv_frame, src->nframes);
        for (i = 0; i < src->nframes; i++) {
            def.frames[i] = src->frames[i];
            def.frames[i].texture_index = src->frames[i].texture_index >= 0 ? import_texture(I, src->frames[i].texture_index) : -1;
            def.frames[i].uv_layer = pl_uv_layer(c, I->rc->uvls[src->frames[i].uv_layer], 1);
        }
    }
    def.mat_borrowed = src->mat != NULL;
    {
        const char *origin = src->origin ? src->origin : I->rid, *there = src->origin_name ? src->origin_name : I->rc->mats[mt];
        def.origin = pl_strndup(&c->keep, origin, strlen(origin));
        def.origin_name = pl_strndup(&c->keep, there, strlen(there));
        if (src->file) def.origin_path = I->path;
    }
    if (c->matdefs[k].defined) {
        const matdef *d = &c->matdefs[k];
        int same = same_v3(d->color, def.color) && d->metallic == def.metallic && d->roughness == def.roughness && same_v3(d->emit, def.emit) &&
                   d->texture == def.texture && !strcmp(d->alpha ? d->alpha : "opaque", def.alpha ? def.alpha : "opaque") &&
                   (d->file ? def.file && !strcmp(d->file, def.file) && d->origin && def.origin && !strcmp(d->origin, def.origin) : !def.file) &&
                   d->nparams == def.nparams && d->anim == def.anim && d->scroll[0] == def.scroll[0] && d->scroll[1] == def.scroll[1] &&
                   d->nframes == def.nframes;
        for (i = 0; same && i < d->nframes; i++)
            same = d->frames[i].duration == def.frames[i].duration && d->frames[i].texture_index == def.frames[i].texture_index &&
                   d->frames[i].uv_layer == def.frames[i].uv_layer &&
                   !memcmp(d->frames[i].matrix, def.frames[i].matrix, sizeof def.frames[i].matrix);
        for (i = 0; same && i < d->nparams; i++)
            same = !strcmp(d->pnames[i], def.pnames[i]) && d->pncomp[i] == def.pncomp[i] && !memcmp(&d->pvals[3 * i], &def.pvals[3 * i], 3 * sizeof(double));
        if (!same) pl_fail(c, "redefined", "material '%s' is already defined differently here; prefix: renames an import's materials and textures", name);
        return I->matmap[mt] = k;
    }
    c->matdefs[k] = def;
    return I->matmap[mt] = k;
}

/* Append mesh m (an object of the referenced run) under transform M, then the placement. */
static void append_mesh(import_ctx *I, const mesh *m, const double *M, int *added_faces) {
    pl_ctx *c = I->c;
    mesh *d = &c->m;
    int v0 = d->nv, f, i, k, flip = xf_det(M) < 0;
    int *vmap = PL_NEW(&c->scratch, int, m->nv + 1), *vs = NULL;
    for (i = 0; i < m->nv; i++) vmap[i] = mesh_add_vert(d, xf_point(M, m->co[i]));
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f], nf;
        vs = PL_NEW(&c->scratch, int, n);
        for (k = 0; k < n; k++) vs[k] = vmap[m->cv[m->fc[f] + (flip ? (n - k) % n : k)]];
        nf = mesh_add_face(d, vs, n, -1);
        d->fmat[nf] = import_material(I, m->fmat[f]);
        d->fflags[nf] = m->fflags[f];
        for (k = 0; k < n; k++) {
            int sc = m->fc[f] + (flip ? (n - k) % n : k);
            d->cuv[2 * (d->fc[nf] + k)] = m->cuv[2 * sc];
            d->cuv[2 * (d->fc[nf] + k) + 1] = m->cuv[2 * sc + 1];
            memcpy(d->ccol + 4 * (d->fc[nf] + k), m->ccol + 4 * sc, sizeof(double) * 4);
        }
        for (k = 0; k < I->rc->ntags; k++)
            if (mesh_face_has_tag(m, f, k)) mesh_face_set_tag(d, nf, I->tagmap[k], 1);
        d->fuvl[nf] = 0;
        for (k = 1; k < m->nuvl; k++) /* other UV layers, by name in this run's table */
            if (m->fuvl[f] & (1u << k)) {
                int dl = pl_uv_layer(c, I->rc->uvls[k], 1), j;
                mesh_ensure_uvl(d, dl);
                for (j = 0; j < n; j++) {
                    int sc = m->fc[f] + (flip ? (n - j) % n : j);
                    d->luv[dl][2 * (d->fc[nf] + j)] = m->luv[k][2 * sc];
                    d->luv[dl][2 * (d->fc[nf] + j) + 1] = m->luv[k][2 * sc + 1];
                }
                d->fuvl[nf] |= 1u << dl;
            }
        (*added_faces)++;
    }
    for (i = 0; i < m->nw; i++) mesh_add_wire(d, vmap[m->wire[2 * i]], vmap[m->wire[2 * i + 1]]);
    for (i = 0; i < m->nea; i++) mesh_set_edge_flags(d, vmap[m->ea[i].a], vmap[m->ea[i].b], m->ea[i].flags, 0);
    (void)v0;
}

/* Copies of this run's objects, one after another, appended to the current one; their faces are selected. */
void pl_append_objects(pl_ctx *c, const int *srcs, int n) {
    static const double id[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    import_ctx I;
    int i, added = 0, f0 = c->m.nf;
    memset(&I, 0, sizeof I);
    I.c = c;
    I.rc = c; /* its own materials and tags, as they are */
    I.prefix = "";
    I.matmap = PL_NEW(&c->scratch, int, c->nmats + 1);
    I.tagmap = PL_NEW(&c->scratch, int, c->ntags + 1);
    for (i = 0; i < c->nmats; i++) I.matmap[i] = i;
    for (i = 0; i < c->ntags; i++) I.tagmap[i] = i;
    for (i = 0; i < n; i++) append_mesh(&I, pl_object_mesh(c, srcs[i]), id, &added);
    select_new_faces(c, f0);
}

/* Property values (a marker's), copied to an arena. */
static const plob_value *copy_value(pl_arena *A, const plob_value *v, int n) {
    plob_value *o = PL_NEW(A, plob_value, n + 1);
    int i, j;
    for (i = 0; i < n; i++) {
        o[i] = v[i];
        if (v[i].string) o[i].string = pl_strndup(A, v[i].string, strlen(v[i].string));
        if (v[i].kind == PLOB_VALUE_LIST || v[i].kind == PLOB_VALUE_RECORD) o[i].items = copy_value(A, v[i].items, v[i].count);
        if (v[i].keys) {
            const char **keys = PL_NEW(A, const char *, v[i].count + 1);
            for (j = 0; j < v[i].count; j++) keys[j] = pl_strndup(A, v[i].keys[j], strlen(v[i].keys[j]));
            o[i].keys = keys;
        }
    }
    return o;
}

/* Append the referenced run's objects (all exported ones, or the one named, exported or not) under M, instances
 * within it flattened into geometry; their markers come along (a nested instance's under its
 * name: `lower.top`). */
static void append_model(import_ctx *I, const pl_ctx *rc, const char *rid, const double *M, const char *only, int *found, int *added,
                         const char *mprefix) {
    pl_ctx *c = I->c;
    import_ctx sub = *I;
    int k, i;
    if (rc != I->rc) { /* a nested instance: its own tables */
        sub.rc = rc;
        sub.rid = rid;
        sub.matmap = PL_NEW(&c->scratch, int, rc->nmats + 1);
        sub.texmap = PL_NEW(&c->scratch, int, rc->ntextures + 1);
        sub.tagmap = PL_NEW(&c->scratch, int, rc->ntags + 1);
        for (i = 0; i < rc->nmats; i++) sub.matmap[i] = -1;
        for (i = 0; i < rc->ntextures; i++) sub.texmap[i] = -1;
        for (i = 0; i < rc->ntags; i++) sub.tagmap[i] = pl_tag(c, rc->tags[i], 1);
    }
    for (k = 0; k < rc->nobjs; k++) {
        const pl_object *o = &rc->objs[k];
        /* a helper (export: false) comes only when it's asked for by name */
        if (only ? strcmp(o->name, only) != 0 : !o->exported) continue;
        (*found)++;
        if (o->kind == PL_OBJ_INSTANCE) {
            double C[12];
            const char *nid = o->ref_id;
            int dummy = 0;
            xf_mul(M, o->xf, C);
            append_model(&sub, pl_result_ctx(o->ref), nid, C, NULL, &dummy, added, pl_sprintf(&c->scratch, "%s%s.", mprefix, o->name));
        } else append_mesh(&sub, pl_object_mesh(rc, k), M, added);
        for (i = 0; i < rc->nmarkers; i++) { /* the object's markers, placed */
            const marker *mk = &rc->markers[i];
            marker *nm;
            const char *mname;
            int j;
            if (mk->obj != k) continue;
            mname = pl_sprintf(&c->keep, "%s%s", mprefix, mk->name);
            for (j = 0; j < c->nmarkers; j++)
                if (c->markers[j].obj == c->curobj && !strcmp(c->markers[j].name, mname))
                    pl_fail(c, "redefined", "object '%s' already has a marker '%s' (imported objects bring their markers)", c->objs[c->curobj].name, mname);
            PL_ARENA_RESERVE(&c->keep, marker, c->markers, c->capmarkers, c->nmarkers + 1);
            nm = &c->markers[c->nmarkers++];
            nm->name = mname;
            nm->obj = c->curobj;
            nm->at = xf_point(M, mk->at);
            nm->props = mk->props ? copy_value(&c->keep, mk->props, 1) : NULL;
            nm->dir = v3_norm(V3(M[0] * mk->dir.x + M[1] * mk->dir.y + M[2] * mk->dir.z, M[4] * mk->dir.x + M[5] * mk->dir.y + M[6] * mk->dir.z,
                                 M[8] * mk->dir.x + M[9] * mk->dir.y + M[10] * mk->dir.z));
        }
    }
}

/* An import's context for the referenced run, whose materials, textures and tags come along by name. */
static void import_begin(pl_ctx *c, import_ctx *I, plob_result *res, const char *id, const char *path) {
    int i;
    memset(I, 0, sizeof *I);
    I->c = c;
    I->path = path;
    I->rc = pl_result_ctx(res);
    I->rid = id;
    I->prefix = opt_str(c, "prefix", "");
    I->matmap = PL_NEW(&c->scratch, int, I->rc->nmats + 1);
    I->texmap = PL_NEW(&c->scratch, int, I->rc->ntextures + 1);
    I->tagmap = PL_NEW(&c->scratch, int, I->rc->ntags + 1);
    for (i = 0; i < I->rc->nmats; i++) I->matmap[i] = -1;
    for (i = 0; i < I->rc->ntextures; i++) I->texmap[i] = -1;
}

/* material.import 'file.plob', names:, prefix: -- another model's materials, without its geometry */
void op_material_import(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *path = opt_str(c, "file", ""), *id;
    const value *names = opt(c, "names");
    plob_result *res = ref_model(c, path, 0, NULL, NULL, NULL, &id);
    import_ctx I;
    int i, k, n = 0;
    import_begin(c, &I, res, id, path);
    if (!names) {
        for (i = 0; i < I.rc->nmats; i++)
            if (I.rc->matdefs[i].defined) import_material(&I, i), n++;
        if (!n) pl_fail(c, "arguments", "model '%s' defines no materials to import", path);
        return;
    }
    for (k = 0; k < names->u.l->n; k++) {
        const char *name = names->u.l->items[k].u.s;
        for (i = 0; i < I.rc->nmats; i++)
            if (I.rc->matdefs[i].defined && !strcmp(I.rc->mats[i], name)) break;
        if (i == I.rc->nmats) pl_fail(c, "unknown-material", "model '%s' defines no material '%s'", path, name);
        import_material(&I, i);
    }
}

/* object 'name', import: 'file.plob#object', at:, rotate:, scale:, prefix:, params: (the new
 * object is current). The copied faces end up selected. */
void pl_import(pl_ctx *c, int obj, const char *spec) {
    const char *hash = strchr(spec, '#'), *path = hash ? pl_strndup(&c->keep, spec, (size_t)(hash - spec)) : spec, *id;
    const value *pv = opt(c, "params");
    int n = pv ? pv->u.r->n : 0, i, found = 0, added = 0;
    const char **pn = PL_NEW(&c->keep, const char *, n + 1);
    int *pnc = PL_NEW(&c->keep, int, n + 1);
    double *pvals = PL_NEW(&c->keep, double, 3 * n + 1), M[12];
    plob_result *res;
    import_ctx I;
    v3 at, s;
    m3 R;
    (void)obj;
    n = ref_params(c, pn, pnc, pvals);
    placement(c, M, &at, &R, &s);
    res = ref_model(c, path, n, pn, pnc, pvals, &id);
    import_begin(c, &I, res, id, path);
    for (i = 0; i < I.rc->ntags; i++) I.tagmap[i] = pl_tag(c, I.rc->tags[i], 1);
    {
        int f0 = c->m.nf;
        append_model(&I, I.rc, id, M, hash ? hash + 1 : NULL, &found, &added, "");
        select_new_faces(c, f0);
    }
    if (hash && !found) pl_fail(c, "unknown-object", "model '%s' has no object '%s'", path, hash + 1);
    if (hash && !added) pl_fail(c, "topology", "object '%s' of model '%s' has no geometry to import", hash + 1, path);
    if (!added) pl_fail(c, "topology", "model '%s' exports no geometry to import", path);
}

/* ------------------------------------------------------------------ the result API */

plob_instance plob_result_instance(const plob_result *r, int obj) {
    plob_instance in;
    const pl_ctx *c = pl_result_ctx((plob_result *)r);
    plob_object o = plob_result_object(r, obj);
    int k;
    memset(&in, 0, sizeof in);
    if (o.kind != PLOB_OBJECT_INSTANCE) return in;
    for (k = 0; k < c->nobjs && pl_result_visible_index(r, k) != obj; k++) {
    }
    in.path = c->objs[k].ref_path;
    in.id = c->objs[k].ref_id;
    in.nparams = c->objs[k].nparams;
    in.param_names = c->objs[k].pnames;
    in.param_ncomp = c->objs[k].pncomp;
    in.param_values = c->objs[k].pvals;
    return in;
}

plob_result *plob_result_instance_result(const plob_result *r, int obj) {
    const pl_ctx *c = pl_result_ctx((plob_result *)r);
    int k;
    if (plob_result_object(r, obj).kind != PLOB_OBJECT_INSTANCE) return NULL;
    for (k = 0; k < c->nobjs && pl_result_visible_index(r, k) != obj; k++) {
    }
    return c->objs[k].ref;
}

typedef struct flatb {
    int nv, capv, nt, capt, nmat, capmat;
    double *pos, *nor, *uv, *tan, *col;
    int has_col;
    int *idx, *tmat, *tobj;
    const char **mats;
} flatb;

static int flat_material(flatb *F, const char *name) {
    int i;
    for (i = 0; i < F->nmat; i++)
        if (!strcmp(F->mats[i], name)) return i;
    PL_RESERVE(const char *, F->mats, F->capmat, F->nmat + 1);
    F->mats[F->nmat] = name;
    return F->nmat++;
}

static void flat_add(flatb *F, plob_result *r, const double *M, int top) {
    int nobj = plob_result_object_count(r), i, k, v, t;
    double d = xf_det(M), sg = d < 0 ? -1 : 1, IT[9];
    /* the inverse transpose of M's 3x3, up to a positive factor: the cofactors, times the sign of det */
    IT[0] = (M[5] * M[10] - M[6] * M[9]) * sg, IT[1] = (M[6] * M[8] - M[4] * M[10]) * sg, IT[2] = (M[4] * M[9] - M[5] * M[8]) * sg;
    IT[3] = (M[2] * M[9] - M[1] * M[10]) * sg, IT[4] = (M[0] * M[10] - M[2] * M[8]) * sg, IT[5] = (M[1] * M[8] - M[0] * M[9]) * sg;
    IT[6] = (M[1] * M[6] - M[2] * M[5]) * sg, IT[7] = (M[2] * M[4] - M[0] * M[6]) * sg, IT[8] = (M[0] * M[5] - M[1] * M[4]) * sg;
    for (i = 0; i < nobj; i++) {
        plob_object o = plob_result_object(r, i);
        plob_tris tr;
        plob_mesh m;
        int v0 = F->nv, *mmap;
        if (!o.exported) continue;
        if (o.kind == PLOB_OBJECT_INSTANCE) {
            double C[12];
            xf_mul(M, o.transform, C);
            flat_add(F, plob_result_instance_result(r, i), C, top < 0 ? i : top);
            continue;
        }
        plob_result_object_tris(r, i, &tr);
        plob_result_object_mesh(r, i, &m);
        if (tr.has_colors) F->has_col = 1;
        mmap = (int *)pl_realloc(NULL, sizeof(int) * (size_t)(m.nmaterials + 1));
        for (k = 0; k < m.nmaterials; k++) mmap[k] = flat_material(F, m.materials[k]);
        if (F->nv + tr.nverts > F->capv) {
            F->capv = (F->nv + tr.nverts) * 2;
            F->pos = (double *)pl_realloc(F->pos, sizeof(double) * 3 * (size_t)F->capv);
            F->nor = (double *)pl_realloc(F->nor, sizeof(double) * 3 * (size_t)F->capv);
            F->uv = (double *)pl_realloc(F->uv, sizeof(double) * 2 * (size_t)F->capv);
            F->col = (double *)pl_realloc(F->col, sizeof(double) * 4 * (size_t)F->capv);
            F->tan = (double *)pl_realloc(F->tan, sizeof(double) * 4 * (size_t)F->capv);
        }
        for (v = 0; v < tr.nverts; v++) {
            const double *p = tr.positions + 3 * v, *n = tr.normals + 3 * v, *tg = tr.tangents + 4 * v;
            v3 q = xf_point(M, V3(p[0], p[1], p[2]));
            v3 nn = v3_norm(V3(IT[0] * n[0] + IT[1] * n[1] + IT[2] * n[2], IT[3] * n[0] + IT[4] * n[1] + IT[5] * n[2], IT[6] * n[0] + IT[7] * n[1] + IT[8] * n[2]));
            v3 tt = v3_norm(V3(M[0] * tg[0] + M[1] * tg[1] + M[2] * tg[2], M[4] * tg[0] + M[5] * tg[1] + M[6] * tg[2], M[8] * tg[0] + M[9] * tg[1] + M[10] * tg[2]));
            double *P = F->pos + 3 * F->nv, *N = F->nor + 3 * F->nv, *T = F->tan + 4 * F->nv;
            P[0] = q.x, P[1] = q.y, P[2] = q.z;
            N[0] = nn.x, N[1] = nn.y, N[2] = nn.z;
            T[0] = tt.x, T[1] = tt.y, T[2] = tt.z, T[3] = tg[3] * sg;
            F->uv[2 * F->nv] = tr.uvs[2 * v];
            F->uv[2 * F->nv + 1] = tr.uvs[2 * v + 1];
            memcpy(F->col + 4 * F->nv, tr.colors + 4 * v, sizeof(double) * 4);
            F->nv++;
        }
        if (F->nt + tr.ntris > F->capt) {
            F->capt = (F->nt + tr.ntris) * 2;
            F->idx = (int *)pl_realloc(F->idx, sizeof(int) * 3 * (size_t)F->capt);
            F->tmat = (int *)pl_realloc(F->tmat, sizeof(int) * (size_t)F->capt);
            F->tobj = (int *)pl_realloc(F->tobj, sizeof(int) * (size_t)F->capt);
        }
        for (t = 0; t < tr.ntris; t++) {
            int *I = F->idx + 3 * F->nt;
            I[0] = v0 + tr.indices[3 * t];
            I[1] = v0 + tr.indices[3 * t + (d < 0 ? 2 : 1)];
            I[2] = v0 + tr.indices[3 * t + (d < 0 ? 1 : 2)];
            F->tmat[F->nt] = mmap[m.face_material[tr.tri_face[t]]];
            F->tobj[F->nt] = top < 0 ? i : top;
            F->nt++;
        }
        pl_free(mmap);
    }
}

void plob_result_flatten(plob_result *r, plob_flat *out) {
    plob_flat **slot = (plob_flat **)pl_result_flat(r);
    if (!*slot) {
        pl_arena *A = pl_result_out(r);
        plob_flat *f = PL_NEW(A, plob_flat, 1);
        flatb F;
        double I[12];
        int i, *neg;
        memset(&F, 0, sizeof F);
        pl_object_identity(I);
        flat_add(&F, r, I, -1);
#define FLAT_KEEP(type, src, n)                                                                                                            \
    do {                                                                                                                                   \
        type *d_ = PL_NEW(A, type, (size_t)(n) + 1);                                                                                       \
        if ((n) > 0) memcpy(d_, src, sizeof(type) * (size_t)(n));                                                                          \
        pl_free(src);                                                                                                                      \
        src = d_;                                                                                                                          \
    } while (0)
        FLAT_KEEP(double, F.pos, 3 * F.nv);
        FLAT_KEEP(double, F.nor, 3 * F.nv);
        FLAT_KEEP(double, F.uv, 2 * F.nv);
        FLAT_KEEP(double, F.col, 4 * F.nv);
        FLAT_KEEP(double, F.tan, 4 * F.nv);
        FLAT_KEEP(int, F.idx, 3 * F.nt);
        FLAT_KEEP(int, F.tmat, F.nt);
        FLAT_KEEP(int, F.tobj, F.nt);
        FLAT_KEEP(const char *, F.mats, F.nmat);
#undef FLAT_KEEP
        neg = PL_NEW(A, int, (size_t)(F.nv > F.nt ? F.nv : F.nt) + 1);
        for (i = 0; i < (F.nv > F.nt ? F.nv : F.nt); i++) neg[i] = -1;
        f->tris.nverts = F.nv;
        f->tris.positions = F.pos;
        f->tris.normals = F.nor;
        f->tris.uvs = F.uv;
        f->tris.colors = F.col;
        f->tris.has_colors = F.has_col;
        {
            const double **lp = PL_NEW(A, const double *, 1);
            lp[0] = F.uv;
            f->tris.nuv_layers = 1;
            f->tris.layer_uvs = lp;
        }
        f->tris.tangents = F.tan;
        f->tris.source_vert = neg;
        f->tris.ntris = F.nt;
        f->tris.indices = F.idx;
        f->tris.tri_face = neg;
        f->tri_material = F.tmat;
        f->tri_object = F.tobj;
        f->nmaterials = F.nmat;
        f->materials = F.mats;
        *slot = f;
    }
    *out = **slot;
}
