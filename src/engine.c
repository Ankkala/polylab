/* The runner (steps, diagnostics) and the public API. */
#include "internal.h"
#include "ops.h"
#include "topo.h"

#include <stdarg.h>
#include <stdio.h>

struct plob_program {
    program p;
};

struct plob_result {
    pl_ctx c;
    const program *prog;
    int steps_run;
    int complete;
    /* objects in the result: indices into c.objs of the non-empty ones */
    int nvis;
    int *vis;
    /* output caches, per object (c.objs index) */
    pl_arena out;
    uint8_t *tris_built;
    plob_tris *tris;
    double **cnormals;
    char hash[17];
    /* the host's files (spec/files.md) */
    int has_host;
    plob_host host;
    char build_hash[17];
    int ndeps, capdeps;
    plob_dependency *deps;
    int owns_refs;        /* the root run owns the reference cache */
    void *flat;           /* plob_result_flatten's (refs.c), in out */
};

pl_arena *pl_result_out(plob_result *r) { return &r->out; }
void **pl_result_flat(plob_result *r) { return &r->flat; }

/* ------------------------------------------------------------------ diagnostics */

static plob_diag *diag_push(pl_ctx *c) {
    plob_diag *d;
    PL_ARENA_RESERVE(&c->keep, plob_diag, c->diags, c->capdiags, c->ndiags + 1);
    d = &c->diags[c->ndiags++];
    memset(d, 0, sizeof *d);
    d->file = c->prog ? c->prog->filename : NULL;
    d->object = -1;
    return d;
}

plob_diag *pl_diag(pl_ctx *c, int severity, const char *code, const char *fmt, ...) {
    va_list ap;
    char buf[1200];
    plob_diag *d;
    int i;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (severity == PLOB_WARNING)
        for (i = 0; i < c->nallow; i++)
            if (!strcmp(c->allow[i], code)) severity = PLOB_INFO;
    d = diag_push(c);
    d->severity = (plob_severity)severity;
    d->code = pl_strndup(&c->keep, code, strlen(code));
    d->message = pl_strndup(&c->keep, buf, strlen(buf));
    d->step = c->step;
    if (c->cur) {
        d->line = c->cur->line;
        d->col = c->cur->col;
    }
    if (severity == PLOB_ERROR) c->nerrors++;
    return d;
}

void pl_diag_elems(pl_ctx *c, plob_diag *d, int kind, const int *items, int n) {
    int per = kind == K_EDGE ? 2 : 1;
    int *copy = PL_NEW(&c->keep, int, per * n + 1);
    memcpy(copy, items, sizeof(int) * (size_t)(per * n));
    d->kind = (plob_kind)kind;
    d->nelems = n;
    d->elems = copy;
    d->object = c->curobj; /* an index of the result's once it's finished (finish_result) */
    if (n > 0) {
        v3 p;
        if (kind == K_VERT) p = c->m.co[items[0]];
        else if (kind == K_EDGE) p = v3_mid(c->m.co[items[0]], c->m.co[items[1]]);
        else p = mesh_face_center(&c->m, items[0]);
        d->has_at = 1;
        d->at[0] = p.x;
        d->at[1] = p.y;
        d->at[2] = p.z;
    }
}

void pl_fail(pl_ctx *c, const char *code, const char *fmt, ...) {
    va_list ap;
    char buf[1200];
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    pl_diag(c, PLOB_ERROR, code, "%s", buf);
    longjmp(c->jb, 1);
}

void pl_fail_at(pl_ctx *c, int line, int col, const char *code, const char *fmt, ...) {
    va_list ap;
    char buf[1200];
    plob_diag *d;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    d = pl_diag(c, PLOB_ERROR, code, "%s", buf);
    if (line) {
        d->line = line;
        d->col = col;
    }
    longjmp(c->jb, 1);
}

/* ------------------------------------------------------------------ name tables */

int pl_material(pl_ctx *c, const char *name) {
    int i;
    for (i = 0; i < c->nmats; i++)
        if (!strcmp(c->mats[i], name)) return i;
    PL_ARENA_RESERVE(&c->keep, const char *, c->mats, c->capmats, c->nmats + 1);
    PL_ARENA_RESERVE(&c->keep, matdef, c->matdefs, c->capmatdefs, c->nmats + 1);
    c->mats[c->nmats] = pl_strndup(&c->keep, name, strlen(name));
    memset(&c->matdefs[c->nmats], 0, sizeof(matdef));
    c->matdefs[c->nmats].texture = -1;
    return c->nmats++;
}

int pl_tag(pl_ctx *c, const char *name, int create) {
    int i;
    for (i = 0; i < c->ntags; i++)
        if (!strcmp(c->tags[i], name)) return i;
    if (!create) return -1;
    PL_ARENA_RESERVE(&c->keep, const char *, c->tags, c->captags, c->ntags + 1);
    c->tags[c->ntags] = pl_strndup(&c->keep, name, strlen(name));
    mesh_ensure_tagw(&c->m, c->ntags + 1);
    return c->ntags++;
}

int pl_uv_layer(pl_ctx *c, const char *name, int create) {
    int i;
    for (i = 0; i < c->nuvl; i++)
        if (!strcmp(c->uvls[i], name)) return i;
    if (!create) return -1;
    if (c->nuvl == 32) pl_fail(c, "arguments", "at most 32 UV layers");
    PL_ARENA_RESERVE(&c->keep, const char *, c->uvls, c->capuvl, c->nuvl + 1);
    c->uvls[c->nuvl] = pl_strndup(&c->keep, name, strlen(name));
    return c->nuvl++;
}

/* ------------------------------------------------------------------ objects and textures */

const mesh *pl_object_mesh(const pl_ctx *c, int obj) {
    return obj == c->curobj ? &c->m : &c->objs[obj].m;
}

/* Make `obj` current: its mesh moves into c->m, the previous current mesh moves out. */
void pl_switch_object(pl_ctx *c, int obj) {
    if (obj == c->curobj) return;
    c->objs[c->curobj].m = c->m;
    c->m = c->objs[obj].m;
    memset(&c->objs[obj].m, 0, sizeof(mesh));
    c->curobj = obj;
}

int pl_add_object(pl_ctx *c, const char *name) {
    pl_object *o;
    PL_ARENA_RESERVE(&c->keep, pl_object, c->objs, c->capobjs, c->nobjs + 1);
    o = &c->objs[c->nobjs];
    memset(o, 0, sizeof *o);
    o->name = pl_strndup(&c->keep, name, strlen(name));
    o->exported = 1;
    mesh_init(&o->m);
    o->kind = PL_OBJ_MESH;
    pl_object_identity(o->xf);
    return c->nobjs++;
}

int pl_texture_find(const pl_ctx *c, const char *name) {
    int i;
    for (i = 0; i < c->ntextures; i++)
        if (!strcmp(c->textures[i].name, name)) return i;
    return -1;
}

void pl_face_tile(const pl_ctx *c, const mesh *m, int f, double *tu, double *tv) {
    const matdef *md = &c->matdefs[m->fmat[f]];
    int t = md->texture;
    if (md->file) { /* a material file: its tile */
        *tu = md->tile[0];
        *tv = md->tile[1];
        return;
    }
    *tu = t >= 0 ? c->textures[t].tile[0] : 1;
    *tv = t >= 0 ? c->textures[t].tile[1] : 1;
}

/* object 'name' [from: 'other' or a list of them | import: 'file.plob#object', at:, rotate:, scale:, prefix:, params:] [export: false] */
void op_object(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", "main"), *imp = opt_str(c, "import", NULL);
    const value *from = opt(c, "from");
    int i, k, found = -1, nsrc = from ? from->u.l->n : 0, *srcs = PL_NEW(&c->scratch, int, nsrc + 1);
    static const char *const place[] = {"at", "rotate", "scale", "prefix", "params"};
    for (i = 0; i < c->nobjs; i++)
        if (!strcmp(c->objs[i].name, name)) found = i;
    for (i = 0; i < 5 && !imp; i++)
        if (opt(c, place[i])) pl_fail(c, "arguments", "object's %s: places an import; it needs import:", place[i]);
    if (imp) {
        if (from) pl_fail(c, "arguments", "an object is a copy (from:) or an import (import:), not both");
        if (found >= 0) pl_fail(c, "redefined", "object '%s' already exists; `import:` creates a new object", name);
        found = pl_add_object(c, name);
        if (opt(c, "export")) c->objs[found].exported = opt_bool(c, "export", 1);
        pl_switch_object(c, found);
        pl_import(c, found, imp);
        return;
    }
    if (from) {
        if (!nsrc) pl_fail(c, "arguments", "from: has no object to copy");
        for (k = 0; k < nsrc; k++) {
            srcs[k] = -1;
            for (i = 0; i < c->nobjs; i++)
                if (!strcmp(c->objs[i].name, from->u.l->items[k].u.s)) srcs[k] = i;
            if (srcs[k] < 0) pl_fail(c, "unknown-object", "there is no object '%s' to copy", from->u.l->items[k].u.s);
            if (nsrc > 1 && c->objs[srcs[k]].kind == PL_OBJ_INSTANCE)
                pl_fail(c, "instance", "'%s' is an instance, with no geometry of its own to copy together with others", from->u.l->items[k].u.s);
        }
        if (found >= 0) pl_fail(c, "redefined", "object '%s' already exists; `from:` creates a new object", name);
    }
    if (found < 0) {
        found = pl_add_object(c, name);
        if (nsrc == 1) {
            mesh_init(&c->objs[found].m);
            mesh_copy(&c->objs[found].m, pl_object_mesh(c, srcs[0]));
        }
    } else if (opt(c, "export") && c->objs[found].exported != opt_bool(c, "export", 1))
        pl_fail(c, "redefined", "object '%s' already exists; give `export:` where it is created", name);
    if (opt(c, "export")) c->objs[found].exported = opt_bool(c, "export", 1);
    pl_switch_object(c, found);
    if (nsrc > 1) pl_append_objects(c, srcs, nsrc);
}

/* texture 'name', file:, size:, tile: */
void op_texture(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", ""), *file = opt_str(c, "file", NULL);
    const value *size = opt(c, "size"), *tile = opt(c, "tile");
    pl_texture *t;
    if (pl_texture_find(c, name) >= 0) pl_fail(c, "redefined", "texture '%s' is already declared", name);
    PL_ARENA_RESERVE(&c->keep, pl_texture, c->textures, c->captextures, c->ntextures + 1);
    t = &c->textures[c->ntextures];
    memset(t, 0, sizeof *t);
    t->name = pl_strndup(&c->keep, name, strlen(name));
    t->file = file ? pl_strndup(&c->keep, file, strlen(file)) : NULL;
    if (size) {
        double w = size->u.l->items[0].u.n, h = size->u.l->items[1].u.n;
        if (w < 1 || h < 1 || w > 16384 || h > 16384 || w != dm_floor(w) || h != dm_floor(h))
            pl_fail(c, "arguments", "texture size is whole pixels, 1..16384");
        t->w = (int)w;
        t->h = (int)h;
    }
    t->linear = !strcmp(opt_str(c, "space", "srgb"), "linear");
    t->key = opt_int(c, "key", -1);
    if (opt(c, "key") && (t->key < 0 || t->key > 255))
        pl_fail(c, "arguments", "key is a palette index, 0..255");
    if (opt(c, "key") && !file) pl_fail(c, "arguments", "key applies to an image file; a baked texture has no palette");
    t->tile[0] = t->tile[1] = 1;
    if (tile) {
        if (tile->k == V_NUM) t->tile[0] = t->tile[1] = tile->u.n;
        else {
            t->tile[0] = tile->u.l->items[0].u.n;
            t->tile[1] = tile->u.l->items[1].u.n;
        }
        if (!(t->tile[0] > 0 && t->tile[1] > 0)) pl_fail(c, "arguments", "tile sizes must be greater than 0");
    }
    c->ntextures++;
}

void pl_clear_groups(pl_ctx *c) {
    pl_arena_free(&c->group_arena);
    c->ngroups = 0;
}

void pl_set_group(pl_ctx *c, const char *name, int kind, const int *items, int n) {
    group *g;
    int per = kind == K_EDGE ? 2 : 1, i;
    if (c->ngroups == (int)(sizeof c->groups / sizeof c->groups[0])) return;
    g = &c->groups[c->ngroups++];
    g->name = name;
    g->kind = kind;
    memset(&g->items, 0, sizeof g->items);
    for (i = 0; i < n * per; i++) iv_push(&c->group_arena, &g->items, items[i]);
}

/* ------------------------------------------------------------------ argument helpers */

const value *opt(pl_ctx *c, const char *name) {
    int n;
    const opdef *d = &ops_table(&n)[c->cur->op];
    int i = op_param_index(d, name);
    if (i < 0) {
        fprintf(stderr, "plob3d internal error: %s has no parameter '%s'\n", d->name, name);
        abort();
    }
    return c->cur->given[i] ? &c->cur->bound[i] : NULL;
}

double opt_num(pl_ctx *c, const char *name, double dflt) {
    const value *v = opt(c, name);
    return v ? v->u.n : dflt;
}

int opt_int(pl_ctx *c, const char *name, int dflt) {
    const value *v = opt(c, name);
    return v ? (int)v->u.n : dflt;
}

int opt_bool(pl_ctx *c, const char *name, int dflt) {
    const value *v = opt(c, name);
    return v ? v->u.b : dflt;
}

const char *opt_str(pl_ctx *c, const char *name, const char *dflt) {
    const value *v = opt(c, name);
    return v ? v->u.s : dflt;
}

v3 opt_vec3(pl_ctx *c, const char *name, v3 dflt) {
    const value *v = opt(c, name);
    return v ? av_vec3(v) : dflt;
}

v3 opt_num_or_vec(pl_ctx *c, const char *name, v3 dflt) {
    const value *v = opt(c, name);
    if (!v) return dflt;
    if (v->k == V_NUM) return V3(v->u.n, v->u.n, v->u.n);
    if (v->u.l->n == 2) return V3(v->u.l->items[0].u.n, v->u.l->items[1].u.n, 1);
    return av_vec3(v);
}

pl_eval pl_run_eval(pl_ctx *c, jmp_buf *jb, char *errbuf) {
    pl_eval E;
    memset(&E, 0, sizeof E);
    E.jb = jb;
    E.A = &c->scratch;
    E.ctx = c;
    E.err = errbuf;
    return E;
}

void pl_eval_failed(pl_ctx *c, pl_eval *E) {
    pl_fail_at(c, E->err_line, E->err_col, E->err_code ? E->err_code : "type", "%s", E->err);
}

/* ------------------------------------------------------------------ running */

static void canonicalize(pl_ctx *c) {
    mesh *m = &c->m;
    int i;
    mesh_compact_corners(m);
    for (i = 0; i < m->nv; i++) {
        v3 *p = &m->co[i];
        if (p->x != p->x || p->y != p->y || p->z != p->z || p->x - p->x != 0 || p->y - p->y != 0 || p->z - p->z != 0) {
            plob_diag *d = pl_diag(c, PLOB_ERROR, "non-finite", "the step produced a vertex with a non-finite coordinate");
            (void)d;
            longjmp(c->jb, 1);
        }
        if (p->x == 0) p->x = 0;
        if (p->y == 0) p->y = 0;
        if (p->z == 0) p->z = 0;
    }
    for (i = 0; i < 2 * m->nc; i++)
        if (m->cuv[i] == 0) m->cuv[i] = 0;
    for (i = 0; i < 4 * m->nc; i++)
        if (m->ccol[i] == 0) m->ccol[i] = 0;
    {
        int k;
        for (k = 1; k < m->nuvl; k++)
            for (i = 0; i < 2 * m->nc; i++)
                if (m->luv[k][i] == 0) m->luv[k][i] = 0;
    }
    /* edge attributes live only as long as their edge (a face edge or a loose edge) */
    if (m->nea) {
        int k = 0;
        mesh_adj(m);
        for (i = 0; i < m->nea; i++)
            if (mesh_edge(m, m->ea[i].a, m->ea[i].b) >= 0) m->ea[k++] = m->ea[i];
        m->nea = k;
    }
}

/* The operations that only move vertices: mirror editing (`symmetry`) applies to them. */
static int moves_vertices(const char *op) {
    static const char *const names[] = {"move", "scale", "rotate", "align", "snap", "moveTo", "drag", "push", "randomize",
                                        "circularize", "twist", "taper", "bend"};
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(op, names[i])) return 1;
    return 0;
}

/* The UV operations that map the selected faces: mirror editing maps their mirror faces too. */
static int maps_uvs(const char *op) {
    return !strncmp(op, "uv.", 3) && strcmp(op, "uv.mirror") != 0 && strcmp(op, "uv.layer") != 0 && strcmp(op, "uv.flipbook") != 0;
}
/* UV operations write the active layer: it is swapped into layer 0's place around them */
static int writes_uvs(const char *op) { return !strncmp(op, "uv.", 3) && strcmp(op, "uv.layer") != 0; }
static void uvl_restore(pl_ctx *c) {
    if (c->uvl_swapped) mesh_swap_uvl(&c->m, c->uvl_swapped);
    c->uvl_swapped = 0;
}

/* Steps that neither make nor remove elements leave the groups of the one before that did
 * (spec/model.md, "Running a step"). */
static int keeps_groups(const char *name) {
    static const char *const keep[] = {"move", "scale", "rotate", "align", "snap", "moveTo", "drag", "push", "randomize", "twist", "taper", "bend",
                                       "tag", "untag", "paint", "smooth", "flat", "fan", "markSharp", "markSeam", "crease", "symmetry",
                                       "marker", "cursorTo", "cursorToSelected", "texture", "expect", "allow", "seed"};
    size_t i;
    if (!strncmp(name, "select.", 7) || !strncmp(name, "uv.", 3) || !strncmp(name, "material", 8)) return 1;
    for (i = 0; i < sizeof keep / sizeof keep[0]; i++)
        if (!strcmp(name, keep[i])) return 1;
    return 0;
}

static int run_step(pl_ctx *c, const stmt *s) {
    int n;
    const opdef *d = &ops_table(&n)[s->op];
    pl_symmetry *sym = NULL;
    c->cur = s;
    c->step = s->step;
    c->uv_near.n = 0;
    if (setjmp(c->jb) != 0) {
        uvl_restore(c);
        pl_arena_free(&c->scratch);
        return 0;
    }
    /* what the last step that made or removed elements made stays readable by select.last */
    if (!keeps_groups(d->name))
        pl_clear_groups(c);
    if (c->objs[c->curobj].kind == PL_OBJ_INSTANCE && !pl_instance_allows(d->name))
        pl_fail(c, "instance", "'%s' is an instance: move, rotate or scale it, or import the model to edit its geometry",
                c->objs[c->curobj].name);
    if (c->objs[c->curobj].kind == PL_OBJ_INSTANCE && pl_instance_transform(c, d->name)) { /* moves the whole instance */
        pl_arena_free(&c->scratch);
        return c->nerrors == 0;
    }
    if (c->sym_axis >= 0 && moves_vertices(d->name)) sym = pl_symmetry_begin(c, c->sym_axis, c->sym_at);
    if (c->uvl_active > 0 && writes_uvs(d->name)) {
        mesh_ensure_uvl(&c->m, c->uvl_active);
        mesh_swap_uvl(&c->m, c->uvl_active);
        c->uvl_swapped = c->uvl_active;
    }
    d->run(c, s->bound, s->given);
    if (sym) pl_symmetry_end(c, sym);
    else if (c->sym_axis >= 0 && maps_uvs(d->name)) pl_symmetry_uvs(c, c->sym_axis, c->sym_at);
    uvl_restore(c);
    canonicalize(c);
    validate_mesh(c, 0);
    pl_arena_free(&c->scratch);
    return c->nerrors == 0;
}

/* Final checks of every non-empty object, the current one last (so the run ends on it). */
static int final_object(pl_ctx *c, int obj) {
    if (setjmp(c->jb) != 0) return 0;
    pl_switch_object(c, obj);
    if (c->nuvl > 1) mesh_ensure_uvl(&c->m, c->nuvl - 1); /* every layer readable through the API */
    if (c->m.nv) validate_mesh(c, 1);
    pl_arena_free(&c->scratch);
    return 1;
}

static void final_checks(pl_ctx *c) {
    int cur = c->curobj, i;
    c->cur = NULL;
    c->step = 0;
    for (i = 0; i < c->nobjs; i++)
        if (i != cur) final_object(c, i);
    final_object(c, cur);
}

static void ctx_init(pl_ctx *c, const program *p) {
    memset(c, 0, sizeof *c);
    c->prog = p;
    mesh_init(&c->m);
    pl_add_object(c, "main");
    c->curobj = 0;
    pl_material(c, "default");
    PL_ARENA_RESERVE(&c->keep, const char *, c->uvls, c->capuvl, 1);
    c->uvls[c->nuvl++] = "default";
    c->max_tris = -1;
    c->sym_axis = -1;
}

/* The result's object list (non-empty objects) and per-object caches. */
static void finish_result(plob_result *r) {
    pl_ctx *c = &r->c;
    int i;
    r->vis = PL_NEW(&r->out, int, c->nobjs + 1);
    for (i = 0; i < c->nobjs; i++) /* instances are objects even without vertices */
        if (pl_object_mesh(c, i)->nv > 0 || c->objs[i].kind == PL_OBJ_INSTANCE) r->vis[r->nvis++] = i;
    for (i = 0; i < c->ndiags; i++)
        if (c->diags[i].object >= 0) c->diags[i].object = pl_result_visible_index(r, c->diags[i].object);
    r->tris_built = PL_NEW(&r->out, uint8_t, c->nobjs + 1);
    r->tris = PL_NEW(&r->out, plob_tris, c->nobjs + 1);
    r->cnormals = PL_NEW(&r->out, double *, c->nobjs + 1);
}

plob_result *plob_run(const plob_program *pp, int last) { return plob_run_with(pp, last, NULL); }

/* rc: the references of the run this one is within, or NULL for a root, which takes `shared` if it's given. */
static plob_result *run_program(const plob_program *pp, int last, const plob_host *host, plob_refs *rc, plob_refs *shared) {
    plob_result *r = (plob_result *)pl_realloc(NULL, sizeof(plob_result));
    const program *p = &pp->p;
    pl_ctx *c = &r->c;
    int k, bad_env;
    memset(r, 0, sizeof *r);
    ctx_init(c, p);
    r->prog = p;
    if (host && host->resolve && host->fetch) {
        r->host = *host;
        r->has_host = 1;
    }
    if (!rc && shared) rc = pl_refs_begin(shared, p);
    if (!rc) { /* a root with references of its own, kept for its lifetime */
        rc = pl_refs_begin(plob_refs_new(), p);
        r->owns_refs = 1;
    }
    c->refs = rc;
    for (k = 0; k < p->ndiags; k++) {
        plob_diag *d = diag_push(c);
        *d = p->diags[k];
        if (d->severity == PLOB_ERROR) c->nerrors++;
    }
    if (!p->ok) {
        finish_result(r);
        return r;
    }
    bad_env = dm_check_environment();
    if (bad_env) {
        pl_diag(c, PLOB_ERROR, "fp-environment",
                "the floating-point environment would make results platform-dependent (code %d:%s%s%s%s%s); build with "
                "-ffp-contract=off and no -ffast-math, and run with default rounding and no flush-to-zero",
                bad_env, bad_env & DM_ENV_CONTRACTION ? " fused multiply-add contraction" : "",
                bad_env & DM_ENV_ROUNDING ? " rounding mode" : "", bad_env & DM_ENV_FLUSH_TO_ZERO ? " flush-to-zero" : "",
                bad_env & DM_ENV_EXCESS_PRECISION ? " excess precision" : "", bad_env & DM_ENV_UNSAFE_MATH ? " unsafe math optimizations" : "");
        finish_result(r);
        return r;
    }
    if (last < 0 || last > p->nsteps) last = p->nsteps;
    for (k = 0; k < last; k++) {
        if (!run_step(c, p->steps[k])) break;
        r->steps_run = k + 1;
    }
    if (r->steps_run == p->nsteps && c->nerrors == 0) {
        r->complete = 1;
        final_checks(c);
    }
    if (r->steps_run == last && c->nerrors == 0) resolve_warnings(c); /* as of here, also when it isn't all of it */
    pl_free(c->checked);
    pl_free(c->touching);
    pl_free(c->regions);
    pl_free(c->old_island);
    c->checked = NULL;
    c->touching = NULL;
    c->regions = NULL;
    c->old_island = NULL;
    finish_result(r);
    return r;
}

/* ------------------------------------------------------------------ API: programs */

plob_result *plob_run_with(const plob_program *pp, int last, const plob_host *host) { return run_program(pp, last, host, NULL, NULL); }

plob_result *plob_run_refs(const plob_program *pp, int last, const plob_host *host, plob_refs *refs) {
    return run_program(pp, last, host, NULL, refs);
}

plob_result *pl_run_nested(const plob_program *pp, const plob_host *host, plob_refs *rc) {
    return run_program(pp, PLOB_ALL_STEPS, host, rc, NULL);
}

const program *pl_program_of(const plob_program *pp) { return &pp->p; }

/* Load a model with values for its params (a referencing file's `params:`). */
plob_program *pl_load_with(const char *source, size_t len, const char *filename, int nover, const char *const *names, const int *nc,
                           const double *vals) {
    program *p = pl_parse(source, len, filename);
    plob_program *pp = (plob_program *)pl_realloc(NULL, sizeof(plob_program));
    int i;
    pp->p = *p;
    pl_free(p);
    pp->p.nover = nover;
    pp->p.ov_names = PL_NEW(&pp->p.arena, const char *, nover + 1);
    pp->p.ov_nc = PL_NEW(&pp->p.arena, int, nover + 1);
    pp->p.ov_vals = PL_NEW(&pp->p.arena, double, 3 * nover + 1);
    for (i = 0; i < nover; i++) {
        pp->p.ov_names[i] = pl_strndup(&pp->p.arena, names[i], strlen(names[i]));
        pp->p.ov_nc[i] = nc[i];
        memcpy(&pp->p.ov_vals[3 * i], &vals[3 * i], 3 * sizeof(double));
    }
    pl_bind_program(&pp->p);
    return pp;
}

plob_program *plob_load(const char *source, size_t len, const char *filename) {
    program *p = pl_parse(source, len, filename);
    plob_program *pp = (plob_program *)pl_realloc(NULL, sizeof(plob_program));
    pp->p = *p;
    pl_free(p);
    pl_bind_program(&pp->p);
    return pp;
}

void plob_program_free(plob_program *pp) {
    if (!pp) return;
    pl_arena_free(&pp->p.arena);
    pl_free(pp);
}

int plob_program_ok(const plob_program *p) { return p->p.ok; }
const char *plob_program_version(const plob_program *p) { return p->p.version; }
int plob_program_diag_count(const plob_program *p) { return p->p.ndiags; }
const plob_diag *plob_program_diag(const plob_program *p, int i) { return &p->p.diags[i]; }
int plob_program_step_count(const plob_program *p) { return p->p.nsteps; }

int plob_program_reference_count(const plob_program *pp) { return pp->p.nrefs; }

plob_reference plob_program_reference(const plob_program *pp, int i) { return pp->p.refs[i]; }

plob_step_info plob_program_step(const plob_program *pp, int step) {
    plob_step_info si;
    memset(&si, 0, sizeof si);
    if (step >= 1 && step <= pp->p.nsteps) {
        const stmt *s = pp->p.steps[step - 1];
        si.line = s->line;
        si.end_line = s->end_line;
        si.op = s->name;
    }
    return si;
}

/* ------------------------------------------------------------------ API: results */

void plob_result_free(plob_result *r) {
    pl_ctx *c;
    if (!r) return;
    c = &r->c;
    mesh_free(&c->m);
    {
        int i;
        for (i = 0; i < c->nobjs; i++)
            if (i != c->curobj) mesh_free(&c->objs[i].m);
        for (i = 0; i < c->nbakes; i++) {
            mesh_free(&c->bakes[i].low);
            mesh_free(&c->bakes[i].high);
        }
    }
    {
        int i;
        for (i = 0; i < c->nmats; i++)
            if (!c->matdefs[i].mat_borrowed) plob_mat_free(c->matdefs[i].mat);
        if (r->owns_refs) plob_refs_free(c->refs);
    }
    pl_arena_free(&c->scratch);
    pl_arena_free(&c->keep);
    pl_arena_free(&c->group_arena);
    pl_arena_free(&r->out);
    pl_free(r);
}

int plob_result_ok(const plob_result *r) { return r->c.nerrors == 0; }
int plob_result_steps_run(const plob_result *r) { return r->steps_run; }
int plob_result_diag_count(const plob_result *r) { return r->c.ndiags; }
const plob_diag *plob_result_diag(const plob_result *r, int i) { return &r->c.diags[i]; }

const char *plob_severity_name(plob_severity s) {
    return s == PLOB_ERROR ? "error" : s == PLOB_WARNING ? "warning" : "info";
}

void plob_result_cursor(const plob_result *r, double out[3]) {
    out[0] = r->c.cursor.x;
    out[1] = r->c.cursor.y;
    out[2] = r->c.cursor.z;
}

static void fill_mesh(const plob_result *r, const mesh *m, plob_mesh *o) {
    memset(o, 0, sizeof *o);
    o->nverts = m->nv;
    o->positions = (const double *)m->co; /* v3 is three packed doubles */
    o->nfaces = m->nf;
    o->face_start = m->fc;
    o->face_size = m->fn;
    o->face_verts = m->cv;
    o->face_material = m->fmat;
    o->face_flags = m->fflags;
    o->nmaterials = r->c.nmats;
    o->materials = r->c.mats;
    o->nloose = m->nw;
    o->loose_edges = m->wire;
    o->selection_kind = (plob_kind)m->selkind;
    o->vert_selected = m->vsel;
    o->face_selected = m->fsel;
    o->nselected_edges = m->nes;
    o->selected_edges = m->esel;
    o->corner_uvs = m->cuv;
    o->corner_colors = m->ccol;
    o->nuv_layers = m->nuvl > 1 ? m->nuvl : 1;
    o->uv_layer_names = r->c.uvls;
    o->corner_uv_layers = m->luv;
    o->face_uv_layers = m->fuvl;
}

/* result object index -> c.objs index (-1: out of range) */
static int obj_index(const plob_result *r, int i) {
    return i >= 0 && i < r->nvis ? r->vis[i] : -1;
}

void plob_result_mesh(const plob_result *r, plob_mesh *o) { fill_mesh(r, &r->c.m, o); }

void plob_result_object_mesh(const plob_result *r, int i, plob_mesh *o) {
    int k = obj_index(r, i);
    if (k < 0) {
        memset(o, 0, sizeof *o);
        return;
    }
    fill_mesh(r, pl_object_mesh(&r->c, k), o);
}

int plob_result_object_count(const plob_result *r) { return r->nvis; }

plob_object plob_result_object(const plob_result *r, int i) {
    plob_object o;
    int k = obj_index(r, i);
    memset(&o, 0, sizeof o);
    if (k >= 0) {
        const pl_object *ob = &r->c.objs[k];
        const double *x = ob->xf;
        o.name = ob->name;
        o.exported = ob->exported;
        o.kind = ob->kind;
        memcpy(o.transform, ob->xf, sizeof o.transform);
        o.mirrored = x[0] * (x[5] * x[10] - x[6] * x[9]) - x[1] * (x[4] * x[10] - x[6] * x[8]) + x[2] * (x[4] * x[9] - x[5] * x[8]) < 0;
    }
    return o;
}

int pl_result_visible_index(const plob_result *r, int obj) {
    int i;
    for (i = 0; i < r->nvis; i++)
        if (r->vis[i] == obj) return i;
    return -1;
}

const char *plob_result_current_object_name(const plob_result *r) { return r->c.objs[r->c.curobj].name; }

int plob_result_symmetry(const plob_result *r, int *axis, double *at) {
    if (axis) *axis = r->c.sym_axis;
    if (at) *at = r->c.sym_at;
    return r->c.sym_axis >= 0;
}

int plob_result_material_count(const plob_result *r) { return r->c.nmats; }

int plob_result_current_object(const plob_result *r) {
    int i;
    for (i = 0; i < r->nvis; i++)
        if (r->vis[i] == r->c.curobj) return i;
    return -1;
}

int plob_result_texture_count(const plob_result *r) { return r->c.ntextures; }

pl_ctx *pl_result_ctx(plob_result *r) { return &r->c; }

int plob_result_bake_count(const plob_result *r) { return r->c.nbakes; }

plob_bake_info plob_result_bake(const plob_result *r, int i) {
    plob_bake_info b;
    const pl_bake *s = &r->c.bakes[i];
    memset(&b, 0, sizeof b);
    b.texture = s->texture;
    b.width = r->c.textures[s->texture].w;
    b.height = r->c.textures[s->texture].h;
    b.map = s->map;
    b.source = r->c.objs[s->source_obj].name;
    b.target = r->c.objs[s->target_obj].name;
    b.step = s->step;
    return b;
}

plob_texture plob_result_texture(const plob_result *r, int i) {
    plob_texture t;
    const pl_texture *s = &r->c.textures[i];
    memset(&t, 0, sizeof t);
    t.name = s->name;
    t.file = s->file;
    t.width = s->w;
    t.height = s->h;
    t.tile[0] = s->tile[0];
    t.tile[1] = s->tile[1];
    t.baked = s->baked;
    t.space = s->linear ? "linear" : "srgb";
    t.key = s->key;
    t.origin = s->origin;
    t.origin_name = s->origin ? (s->origin_name ? s->origin_name : s->name) : NULL;
    return t;
}

plob_material plob_result_material(const plob_result *r, int i) {
    plob_material mt;
    const matdef *md = &r->c.matdefs[i];
    memset(&mt, 0, sizeof mt);
    mt.name = r->c.mats[i];
    mt.defined = md->defined;
    mt.color[0] = md->defined ? md->color.x : 0.8;
    mt.color[1] = md->defined ? md->color.y : 0.8;
    mt.color[2] = md->defined ? md->color.z : 0.8;
    mt.metallic = md->metallic;
    mt.roughness = md->defined ? md->roughness : 0.8;
    mt.emit[0] = md->emit.x;
    mt.emit[1] = md->emit.y;
    mt.emit[2] = md->emit.z;
    mt.texture_index = md->texture;
    mt.alpha = md->defined && md->alpha ? md->alpha : "opaque";
    mt.texture = md->texture >= 0 ? r->c.textures[md->texture].name : NULL;
    mt.file = md->defined ? md->file : NULL;
    mt.animation = md->defined ? md->anim : 0;
    mt.scroll[0] = md->scroll[0];
    mt.scroll[1] = md->scroll[1];
    mt.nframes = md->nframes;
    mt.frames = md->frames;
    mt.origin = md->defined ? md->origin : NULL;
    mt.origin_name = mt.origin ? md->origin_name : NULL;
    if (mt.file) {
        mt.tile[0] = md->tile[0];
        mt.tile[1] = md->tile[1];
    }
    return mt;
}

const plob_mat *plob_result_material_file(const plob_result *r, int i) {
    return i >= 0 && i < r->c.nmats && r->c.matdefs[i].defined && r->c.matdefs[i].file ? r->c.matdefs[i].mat : NULL;
}

int plob_result_tag_count(const plob_result *r) { return r->c.ntags; }
const char *plob_result_tag_name(const plob_result *r, int tag) { return r->c.tags[tag]; }
int plob_result_face_has_tag(const plob_result *r, int face, int tag) { return mesh_face_has_tag(&r->c.m, face, tag); }
uint32_t plob_result_edge_flags(const plob_result *r, int a, int b) { return mesh_edge_flags(&r->c.m, a, b); }

int plob_result_object_face_has_tag(const plob_result *r, int i, int face, int tag) {
    int k = obj_index(r, i);
    return k < 0 ? 0 : mesh_face_has_tag(pl_object_mesh(&r->c, k), face, tag);
}

uint32_t plob_result_object_edge_flags(const plob_result *r, int i, int a, int b) {
    int k = obj_index(r, i);
    return k < 0 ? 0 : mesh_edge_flags(pl_object_mesh(&r->c, k), a, b);
}
int plob_result_marker_count(const plob_result *r) { return r->c.nmarkers; }

plob_marker plob_result_marker(const plob_result *r, int i) {
    plob_marker mk;
    const marker *s = &r->c.markers[i];
    mk.name = s->name;
    mk.object = pl_result_visible_index(r, s->obj);
    mk.at[0] = s->at.x;
    mk.at[1] = s->at.y;
    mk.at[2] = s->at.z;
    mk.dir[0] = s->dir.x;
    mk.dir[1] = s->dir.y;
    mk.dir[2] = s->dir.z;
    mk.props = s->props;
    return mk;
}

const plob_value *plob_value_get(const plob_value *record, const char *key) {
    int i;
    if (!record || record->kind != PLOB_VALUE_RECORD) return NULL;
    for (i = 0; i < record->count; i++)
        if (!strcmp(record->keys[i], key)) return &record->items[i];
    return NULL;
}

static const double *object_corner_normals(plob_result *r, int k) {
    if (!r->cnormals[k]) {
        mesh *m = (mesh *)pl_object_mesh(&r->c, k);
        v3 *cn = PL_NEW(&r->out, v3, m->nc + 1);
        double *out = PL_NEW(&r->out, double, 3 * m->nc + 3);
        int i;
        corner_normals(m, &r->out, cn);
        for (i = 0; i < m->nc; i++) {
            out[3 * i] = cn[i].x;
            out[3 * i + 1] = cn[i].y;
            out[3 * i + 2] = cn[i].z;
        }
        r->cnormals[k] = out;
    }
    return r->cnormals[k];
}

const double *plob_result_corner_normals(plob_result *r) { return object_corner_normals(r, r->c.curobj); }

const double *plob_result_object_corner_normals(plob_result *r, int i) {
    int k = obj_index(r, i);
    return k < 0 ? NULL : object_corner_normals(r, k);
}

/* ------------------------------------------------------------------ canonical hash */

static void hash_value(pl_hash *h, const plob_value *v) {
    int i;
    ph_u32(h, (uint32_t)v->kind);
    if (v->kind == PLOB_VALUE_NUMBER) ph_f64(h, v->number);
    else if (v->kind == PLOB_VALUE_BOOL) ph_u32(h, v->number != 0);
    else if (v->kind == PLOB_VALUE_STRING) ph_str(h, v->string);
    else {
        ph_u32(h, (uint32_t)v->count);
        for (i = 0; i < v->count; i++) {
            if (v->keys) ph_str(h, v->keys[i]);
            hash_value(h, &v->items[i]);
        }
    }
}

static void hash_bake(pl_hash *h, const pl_ctx *c, const pl_bake *b) {
    int i;
    ph_str(h, c->textures[b->texture].name);
    ph_str(h, b->map);
    ph_str(h, c->objs[b->source_obj].name);
    ph_str(h, c->objs[b->target_obj].name);
    ph_u32(h, (uint32_t)b->nowners);
    for (i = 0; i < b->nowners; i++) ph_u32(h, (uint32_t)b->owners[i]);
    ph_f64(h, b->sun.x);
    ph_f64(h, b->sun.y);
    ph_f64(h, b->sun.z);
    ph_f64(h, b->sun_color.x);
    ph_f64(h, b->sun_color.y);
    ph_f64(h, b->sun_color.z);
    ph_f64(h, b->sky_color.x);
    ph_f64(h, b->sky_color.y);
    ph_f64(h, b->sky_color.z);
    ph_f64(h, b->ground_color.x);
    ph_f64(h, b->ground_color.y);
    ph_f64(h, b->ground_color.z);
    ph_f64(h, b->sun_angle);
    ph_f64(h, b->ao_distance);
    ph_u32(h, (uint32_t)b->samples);
    ph_u32(h, (uint32_t)b->supersample);
    ph_f64(h, b->cage);
    ph_f64(h, b->reach);
    ph_u32(h, (uint32_t)b->padding);
    ph_u32(h, (uint32_t)(b->seed & 0xffffffffu));
    ph_u32(h, (uint32_t)(b->seed >> 32));
    ph_u32(h, (uint32_t)b->floor);
    ph_f64(h, b->range[0]);
    ph_f64(h, b->range[1]);
}

/* ------------------------------------------------------------------ the host's files */

plob_result *pl_ctx_result(pl_ctx *c) { return (plob_result *)(void *)c; } /* c is the result's first member */

/* The id of path as named from `from` (NULL: the root); 0 on failure. */
int pl_result_resolve(plob_result *r, const char *from, const char *path, char *id, size_t idlen, char *err, size_t errlen) {
    if (!r->has_host) {
        if (err && errlen) snprintf(err, errlen, "no host was given to resolve '%s'", path);
        return 0;
    }
    id[0] = 0;
    if (r->host.resolve(r->host.user, from ? from : r->prog->filename, path, id, idlen, err, errlen) != 0) {
        if (err && errlen && !err[0]) snprintf(err, errlen, "can't resolve '%s'", path);
        return 0;
    }
    return 1;
}

int pl_result_fetch(plob_result *r, const char *from, const char *path, uint8_t **data, size_t *size, char *idout, size_t idlen,
                    char *err, size_t errlen) {
    char id[1024];
    plob_bytes b;
    *data = NULL;
    *size = 0;
    if (err && errlen) err[0] = 0;
    if (!r->has_host) {
        if (err && errlen) snprintf(err, errlen, "no host was given to fetch '%s'", path);
        return 0;
    }
    id[0] = 0;
    if (r->host.resolve(r->host.user, from ? from : r->prog->filename, path, id, sizeof id, err, errlen) != 0) {
        if (err && errlen && !err[0]) snprintf(err, errlen, "can't resolve '%s'", path);
        return 0;
    }
    memset(&b, 0, sizeof b);
    if (r->host.fetch(r->host.user, id, &b, err, errlen) != 0 || (!b.data && b.size)) {
        if (err && errlen && !err[0]) snprintf(err, errlen, "can't read '%s'", path);
        return 0;
    }
    *data = (uint8_t *)pl_realloc(NULL, b.size + 1);
    if (b.size) memcpy(*data, b.data, b.size);
    *size = b.size;
    if (r->host.release) r->host.release(r->host.user, id, &b);
    if (idout && idlen) snprintf(idout, idlen, "%s", id);
    return 1;
}

static void hex16(uint64_t x, char *out) {
    static const char hexd[] = "0123456789abcdef";
    int i;
    for (i = 0; i < 16; i++) out[i] = hexd[(x >> (60 - 4 * i)) & 15];
    out[16] = 0;
}

static const char *ref_kind_name(plob_ref_kind k) {
    return k == PLOB_REF_IMAGE ? "image" : k == PLOB_REF_MATERIAL ? "material" : k == PLOB_REF_MODEL ? "model" : "?";
}

/* The content hash of a reference (spec/files.md) into hx, listing it and what it uses in r->deps.
 * An image's is the hash of its bytes; a material's also covers the files it uses. */
static int content_hash(plob_result *r, const char *from, plob_ref_kind kind, const char *path, char *hx, char *err, size_t errlen, int depth) {
    uint8_t *data;
    size_t size;
    char id[1024], bytes_hex[17];
    pl_hash ch;
    int slot, k;
    if (depth > 16) {
        if (err && errlen) snprintf(err, errlen, "'%s': files reference files more than 16 deep (a cycle?)", path);
        return 0;
    }
    if (!pl_result_resolve(r, from, path, id, sizeof id, err, errlen)) return 0;
    for (k = 0; k < r->ndeps; k++) /* each file is read once */
        if (!strcmp(r->deps[k].id, id) && r->deps[k].kind == kind) {
            if (!r->deps[k].hash) { /* still being hashed: it uses itself */
                if (err && errlen) snprintf(err, errlen, "'%s' uses itself: the files it references lead back to it", path);
                return 0;
            }
            memcpy(hx, r->deps[k].hash, 17);
            return 1;
        }
    if (!pl_result_fetch(r, from, path, &data, &size, id, sizeof id, err, errlen)) return 0;
    ph_init(&ch);
    ph_bytes(&ch, data, size);
    hex16(ch.h, bytes_hex);
    PL_ARENA_RESERVE(&r->out, plob_dependency, r->deps, r->capdeps, r->ndeps + 1);
    slot = r->ndeps++;
    r->deps[slot].id = pl_strndup(&r->out, id, strlen(id));
    r->deps[slot].path = pl_strndup(&r->out, path, strlen(path));
    r->deps[slot].from = pl_strndup(&r->out, from ? from : r->prog->filename, strlen(from ? from : r->prog->filename));
    r->deps[slot].kind = kind;
    r->deps[slot].hash = NULL;
    if (kind == PLOB_REF_MATERIAL) {
        plob_mat *m = plob_mat_load((const char *)data, size, id);
        const char *mid = r->deps[slot].id;
        pl_hash mh;
        pl_free(data);
        data = NULL;
        ph_init(&mh);
        ph_str(&mh, "plobmat-content");
        ph_str(&mh, bytes_hex);
        ph_u32(&mh, (uint32_t)plob_mat_reference_count(m));
        for (k = 0; k < plob_mat_reference_count(m); k++) {
            plob_reference ref = plob_mat_reference(m, k);
            char sub[17];
            if (!content_hash(r, mid, ref.kind, ref.path, sub, err, errlen, depth + 1)) {
                plob_mat_free(m);
                return 0;
            }
            ph_str(&mh, ref_kind_name(ref.kind));
            ph_str(&mh, ref.path);
            ph_str(&mh, sub);
        }
        plob_mat_free(m);
        hex16(mh.h, hx);
    } else if (kind == PLOB_REF_MODEL) { /* a model: its bytes and what it uses */
        plob_program *pp = plob_load((const char *)data, size, r->deps[slot].id);
        const char *mid = r->deps[slot].id;
        pl_hash mh;
        pl_free(data);
        data = NULL;
        ph_init(&mh);
        ph_str(&mh, "plob3d-content");
        ph_str(&mh, bytes_hex);
        ph_u32(&mh, (uint32_t)plob_program_reference_count(pp));
        for (k = 0; k < plob_program_reference_count(pp); k++) {
            plob_reference ref = plob_program_reference(pp, k);
            char sub[17];
            if (!content_hash(r, mid, ref.kind, ref.path, sub, err, errlen, depth + 1)) {
                plob_program_free(pp);
                return 0;
            }
            ph_str(&mh, ref_kind_name(ref.kind));
            ph_str(&mh, ref.path);
            ph_str(&mh, sub);
        }
        plob_program_free(pp);
        hex16(mh.h, hx);
    } else memcpy(hx, bytes_hex, 17);
    pl_free(data);
    r->deps[slot].hash = pl_strndup(&r->out, hx, 16);
    return 1;
}

const char *plob_result_build_hash(plob_result *r, char *err, size_t errlen) {
    const program *p = r->prog;
    pl_hash h;
    int i;
    if (r->build_hash[0]) return r->build_hash;
    ph_init(&h);
    ph_str(&h, "plob3d-build");
    ph_str(&h, plob_result_hash(r));
    ph_u32(&h, (uint32_t)p->nrefs);
    r->deps = NULL; /* the earlier list stays in r->out */
    r->ndeps = 0;
    r->capdeps = 0;
    for (i = 0; i < p->nrefs; i++) {
        char hx[17];
        if (!content_hash(r, NULL, p->refs[i].kind, p->refs[i].path, hx, err, errlen, 0)) return NULL;
        ph_str(&h, ref_kind_name(p->refs[i].kind));
        ph_str(&h, p->refs[i].path);
        ph_str(&h, hx);
    }
    hex16(h.h, r->build_hash);
    return r->build_hash;
}

int plob_result_dependency_count(const plob_result *r) { return r->ndeps; }

int pl_result_has_host(const plob_result *r) { return r->has_host; }
const plob_host *pl_result_host(const plob_result *r) { return r->has_host ? &r->host : NULL; }

plob_dependency plob_result_dependency(const plob_result *r, int i) { return r->deps[i]; }

const char *plob_result_hash(plob_result *r) {
    pl_hash h;
    const pl_ctx *c = &r->c;
    int i, k, t, o;
    static const char hexd[] = "0123456789abcdef";
    ph_init(&h);
    ph_str(&h, "plob3d-result");
    ph_str(&h, r->prog->version);
    ph_u32(&h, (uint32_t)r->nvis);
    for (o = 0; o < r->nvis; o++) {
        const mesh *m = pl_object_mesh(c, r->vis[o]);
        const pl_object *ob = &c->objs[r->vis[o]];
        ph_str(&h, ob->name);
        ph_u32(&h, (uint32_t)ob->exported);
        ph_u32(&h, (uint32_t)ob->kind);
        for (i = 0; i < 12; i++) ph_f64(&h, ob->xf[i]);
        if (ob->kind == PL_OBJ_INSTANCE) { /* the reference as written: path and params */
            ph_str(&h, ob->ref_path);
            ph_u32(&h, (uint32_t)ob->nparams);
            for (i = 0; i < ob->nparams; i++) {
                ph_str(&h, ob->pnames[i]);
                ph_u32(&h, (uint32_t)ob->pncomp[i]);
                for (k = 0; k < ob->pncomp[i]; k++) ph_f64(&h, ob->pvals[3 * i + k]);
            }
            continue;
        }
        ph_u32(&h, (uint32_t)m->nv);
        for (i = 0; i < m->nv; i++) {
            ph_f64(&h, m->co[i].x);
            ph_f64(&h, m->co[i].y);
            ph_f64(&h, m->co[i].z);
        }
        ph_u32(&h, (uint32_t)m->nf);
        for (i = 0; i < m->nf; i++) {
            ph_u32(&h, (uint32_t)m->fn[i]);
            for (k = 0; k < m->fn[i]; k++) ph_u32(&h, (uint32_t)mesh_fv(m, i, k));
            ph_str(&h, c->mats[m->fmat[i]]);
            ph_u32(&h, m->fflags[i]);
            for (t = 0; t < c->ntags; t++)
                if (mesh_face_has_tag(m, i, t)) ph_str(&h, c->tags[t]);
            ph_u32(&h, 0xffffffffu);
            if (m->fflags[i] & FF_HAS_UV)
                for (k = 0; k < m->fn[i]; k++) {
                    ph_f64(&h, m->cuv[2 * (m->fc[i] + k)]);
                    ph_f64(&h, m->cuv[2 * (m->fc[i] + k) + 1]);
                }
            if (m->fflags[i] & FF_HAS_COLOR)
                for (k = 0; k < 4 * m->fn[i]; k++) ph_f64(&h, m->ccol[4 * m->fc[i] + k]);
            if (m->fuvl[i]) { /* UVs in other layers */
                int l;
                ph_u32(&h, m->fuvl[i]);
                for (l = 1; l < m->nuvl; l++)
                    if (m->fuvl[i] & (1u << l)) {
                        ph_str(&h, c->uvls[l]);
                        for (k = 0; k < 2 * m->fn[i]; k++) ph_f64(&h, m->luv[l][2 * m->fc[i] + k]);
                    }
            }
        }
        ph_u32(&h, (uint32_t)m->nw);
        for (i = 0; i < 2 * m->nw; i++) ph_u32(&h, (uint32_t)m->wire[i]);
        ph_u32(&h, (uint32_t)m->nea);
        for (i = 0; i < m->nea; i++) {
            ph_u32(&h, (uint32_t)m->ea[i].a);
            ph_u32(&h, (uint32_t)m->ea[i].b);
            ph_u32(&h, m->ea[i].flags);
        }
    }
    ph_u32(&h, (uint32_t)c->ntextures);
    for (i = 0; i < c->ntextures; i++) {
        const pl_texture *tx = &c->textures[i];
        ph_str(&h, tx->name);
        ph_str(&h, tx->file ? tx->file : "");
        ph_u32(&h, (uint32_t)tx->w);
        ph_u32(&h, (uint32_t)tx->h);
        ph_f64(&h, tx->tile[0]);
        ph_f64(&h, tx->tile[1]);
        ph_u32(&h, (uint32_t)tx->baked);
        ph_str(&h, tx->linear ? "linear" : "srgb");
        ph_u32(&h, (uint32_t)tx->key);
        ph_str(&h, tx->origin_path ? tx->origin_path : "");
    }
    ph_u32(&h, (uint32_t)c->nmats);
    for (i = 0; i < c->nmats; i++) {
        const matdef *md = &c->matdefs[i];
        ph_str(&h, c->mats[i]);
        ph_u32(&h, (uint32_t)md->defined);
        if (!md->defined) continue;
        ph_f64(&h, md->color.x);
        ph_f64(&h, md->color.y);
        ph_f64(&h, md->color.z);
        ph_f64(&h, md->metallic);
        ph_f64(&h, md->roughness);
        ph_f64(&h, md->emit.x);
        ph_f64(&h, md->emit.y);
        ph_f64(&h, md->emit.z);
        ph_str(&h, md->texture >= 0 ? c->textures[md->texture].name : "");
        ph_str(&h, md->alpha ? md->alpha : "opaque");
        ph_u32(&h, (uint32_t)md->anim); /* material.animate */
        if (md->anim == PLOB_ANIM_SCROLL) {
            ph_f64(&h, md->scroll[0]);
            ph_f64(&h, md->scroll[1]);
        } else if (md->anim == PLOB_ANIM_FRAMES) {
            ph_u32(&h, (uint32_t)md->nframes);
            for (k = 0; k < md->nframes; k++) {
                ph_f64(&h, md->frames[k].duration);
                for (t = 0; t < 6; t++) ph_f64(&h, md->frames[k].matrix[t]);
                ph_str(&h, md->frames[k].texture_index >= 0 ? c->textures[md->frames[k].texture_index].name : "");
                ph_str(&h, c->uvls[md->frames[k].uv_layer]);
            }
        }
        ph_str(&h, md->file ? md->file : "");
        if (md->file) {
            ph_str(&h, md->origin_path ? md->origin_path : "");
            ph_u32(&h, (uint32_t)md->nparams);
            for (k = 0; k < md->nparams; k++) {
                ph_str(&h, md->pnames[k]);
                ph_u32(&h, (uint32_t)md->pncomp[k]);
                for (t = 0; t < md->pncomp[k]; t++) ph_f64(&h, md->pvals[3 * k + t]);
            }
        }
    }
    ph_u32(&h, (uint32_t)c->nmarkers);
    for (i = 0; i < c->nmarkers; i++) {
        ph_str(&h, c->markers[i].name);
        ph_str(&h, c->objs[c->markers[i].obj].name);
        ph_f64(&h, c->markers[i].at.x);
        ph_f64(&h, c->markers[i].at.y);
        ph_f64(&h, c->markers[i].at.z);
        ph_f64(&h, c->markers[i].dir.x);
        ph_f64(&h, c->markers[i].dir.y);
        ph_f64(&h, c->markers[i].dir.z);
    }
    ph_u32(&h, (uint32_t)c->nbakes);
    for (i = 0; i < c->nbakes; i++) hash_bake(&h, c, &c->bakes[i]);
    for (i = 0; i < c->nmarkers; i++)
        if (c->markers[i].props) {
            ph_u32(&h, (uint32_t)i);
            hash_value(&h, c->markers[i].props);
        }
    for (i = 0; i < 16; i++) r->hash[i] = hexd[(h.h >> (60 - 4 * i)) & 15];
    r->hash[16] = 0;
    return r->hash;
}

/* ------------------------------------------------------------------ triangles with split normals */


static void object_tris(plob_result *r, int obj, plob_tris *o) {
    if (!r->tris_built[obj]) {
        const mesh *m = pl_object_mesh(&r->c, obj);
        int *cmap = PL_NEW(&r->out, int, m->nc + 1);
        pl_render_tris(m, &r->out, &r->tris[obj], cmap);
        r->tris_built[obj] = 1;
    }
    *o = r->tris[obj];
}

void plob_result_tris(plob_result *r, plob_tris *o) { object_tris(r, r->c.curobj, o); }

void plob_result_object_tris(plob_result *r, int i, plob_tris *o) {
    int k = obj_index(r, i);
    if (k < 0) {
        memset(o, 0, sizeof *o);
        return;
    }
    object_tris(r, k, o);
}

