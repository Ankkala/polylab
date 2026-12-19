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
    /* output caches */
    int tris_built;
    pl_arena out;
    plob_tris tris;
    char hash[17];
    double *cnormals;
};

/* ------------------------------------------------------------------ diagnostics */

static plob_diag *diag_push(pl_ctx *c) {
    plob_diag *d;
    PL_RESERVE(plob_diag, c->diags, c->capdiags, c->ndiags + 1);
    d = &c->diags[c->ndiags++];
    memset(d, 0, sizeof *d);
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
    PL_RESERVE(const char *, c->mats, c->capmats, c->nmats + 1);
    PL_RESERVE(matdef, c->matdefs, c->capmatdefs, c->nmats + 1);
    c->mats[c->nmats] = pl_strndup(&c->keep, name, strlen(name));
    memset(&c->matdefs[c->nmats], 0, sizeof(matdef));
    return c->nmats++;
}

int pl_tag(pl_ctx *c, const char *name, int create) {
    int i;
    for (i = 0; i < c->ntags; i++)
        if (!strcmp(c->tags[i], name)) return i;
    if (!create) return -1;
    PL_RESERVE(const char *, c->tags, c->captags, c->ntags + 1);
    c->tags[c->ntags] = pl_strndup(&c->keep, name, strlen(name));
    mesh_ensure_tagw(&c->m, c->ntags + 1);
    return c->ntags++;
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
    /* edge attributes live only as long as their edge (a face edge or a loose edge) */
    if (m->nea) {
        int k = 0;
        mesh_adj(m);
        for (i = 0; i < m->nea; i++)
            if (mesh_edge(m, m->ea[i].a, m->ea[i].b) >= 0) m->ea[k++] = m->ea[i];
        m->nea = k;
    }
}

static int run_step(pl_ctx *c, const stmt *s) {
    int n;
    const opdef *d = &ops_table(&n)[s->op];
    c->cur = s;
    c->step = s->step;
    if (setjmp(c->jb) != 0) {
        pl_arena_free(&c->scratch);
        return 0;
    }
    /* groups from the previous step stay readable by select.last; anything else clears them */
    if (strcmp(d->name, "select.last") != 0 && strncmp(d->name, "select.", 7) != 0 && strcmp(d->name, "material") != 0 &&
        strcmp(d->name, "tag") != 0 && strcmp(d->name, "untag") != 0 && strcmp(d->name, "smooth") != 0 &&
        strcmp(d->name, "flat") != 0)
        pl_clear_groups(c);
    d->run(c, s->bound, s->given);
    canonicalize(c);
    validate_mesh(c, 0);
    pl_arena_free(&c->scratch);
    return c->nerrors == 0;
}

static void final_checks(pl_ctx *c) {
    c->cur = NULL;
    c->step = 0;
    if (setjmp(c->jb) != 0) return;
    validate_mesh(c, 1);
    pl_arena_free(&c->scratch);
}

static void ctx_init(pl_ctx *c, const program *p) {
    memset(c, 0, sizeof *c);
    c->prog = p;
    mesh_init(&c->m);
    pl_material(c, "default");
    c->max_tris = -1;
}

plob_result *plob_run(const plob_program *pp, int last) {
    plob_result *r = (plob_result *)pl_realloc(NULL, sizeof(plob_result));
    const program *p = &pp->p;
    pl_ctx *c = &r->c;
    int k, env;
    memset(r, 0, sizeof *r);
    ctx_init(c, p);
    r->prog = p;
    for (k = 0; k < p->ndiags; k++) {
        plob_diag *d = diag_push(c);
        *d = p->diags[k];
        if (d->severity == PLOB_ERROR) c->nerrors++;
    }
    if (!p->ok) return r;
    env = dm_check_environment();
    if (env) {
        pl_diag(c, PLOB_ERROR, "fp-environment",
                "the floating-point environment would make results platform-dependent (code %d:%s%s%s%s%s); build with "
                "-ffp-contract=off and no -ffast-math, and run with default rounding and no flush-to-zero",
                env, env & DM_ENV_CONTRACTION ? " fused multiply-add contraction" : "", env & DM_ENV_ROUNDING ? " rounding mode" : "",
                env & DM_ENV_FLUSH_TO_ZERO ? " flush-to-zero" : "", env & DM_ENV_EXCESS_PRECISION ? " excess precision" : "",
                env & DM_ENV_UNSAFE_MATH ? " unsafe math optimizations" : "");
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
    return r;
}

/* ------------------------------------------------------------------ API: programs */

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
    pl_free(pp->p.diags);
    pl_arena_free(&pp->p.arena);
    pl_free(pp);
}

int plob_program_ok(const plob_program *p) { return p->p.ok; }
const char *plob_program_version(const plob_program *p) { return p->p.version; }
int plob_program_diag_count(const plob_program *p) { return p->p.ndiags; }
const plob_diag *plob_program_diag(const plob_program *p, int i) { return &p->p.diags[i]; }
int plob_program_step_count(const plob_program *p) { return p->p.nsteps; }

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
    pl_free(c->mats);
    pl_free(c->matdefs);
    pl_free(c->tags);
    pl_free(c->markers);
    pl_free(c->diags);
    pl_free(c->vkeys);
    pl_free(c->wdiags);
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

void plob_result_mesh(const plob_result *r, plob_mesh *o) {
    const mesh *m = &r->c.m;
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
    mt.texture = md->texture;
    return mt;
}

int plob_result_tag_count(const plob_result *r) { return r->c.ntags; }
const char *plob_result_tag_name(const plob_result *r, int tag) { return r->c.tags[tag]; }
int plob_result_face_has_tag(const plob_result *r, int face, int tag) { return mesh_face_has_tag(&r->c.m, face, tag); }
uint32_t plob_result_edge_flags(const plob_result *r, int a, int b) { return mesh_edge_flags(&r->c.m, a, b); }
int plob_result_marker_count(const plob_result *r) { return r->c.nmarkers; }

plob_marker plob_result_marker(const plob_result *r, int i) {
    plob_marker mk;
    const marker *s = &r->c.markers[i];
    mk.name = s->name;
    mk.at[0] = s->at.x;
    mk.at[1] = s->at.y;
    mk.at[2] = s->at.z;
    mk.dir[0] = s->dir.x;
    mk.dir[1] = s->dir.y;
    mk.dir[2] = s->dir.z;
    return mk;
}

const double *plob_result_corner_normals(plob_result *r) {
    if (!r->cnormals) {
        mesh *m = &r->c.m;
        v3 *cn = PL_NEW(&r->out, v3, m->nc + 1);
        int i;
        corner_normals(m, &r->out, cn);
        r->cnormals = PL_NEW(&r->out, double, 3 * m->nc + 3);
        for (i = 0; i < m->nc; i++) {
            r->cnormals[3 * i] = cn[i].x;
            r->cnormals[3 * i + 1] = cn[i].y;
            r->cnormals[3 * i + 2] = cn[i].z;
        }
    }
    return r->cnormals;
}

/* ------------------------------------------------------------------ canonical hash */

const char *plob_result_hash(plob_result *r) {
    pl_hash h;
    const mesh *m = &r->c.m;
    const pl_ctx *c = &r->c;
    int i, k, t;
    static const char hexd[] = "0123456789abcdef";
    ph_init(&h);
    ph_str(&h, "plob3d-result");
    ph_str(&h, r->prog->version);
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
    }
    ph_u32(&h, (uint32_t)m->nw);
    for (i = 0; i < 2 * m->nw; i++) ph_u32(&h, (uint32_t)m->wire[i]);
    ph_u32(&h, (uint32_t)m->nea);
    for (i = 0; i < m->nea; i++) {
        ph_u32(&h, (uint32_t)m->ea[i].a);
        ph_u32(&h, (uint32_t)m->ea[i].b);
        ph_u32(&h, m->ea[i].flags);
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
        ph_str(&h, md->texture ? md->texture : "");
    }
    ph_u32(&h, (uint32_t)c->nmarkers);
    for (i = 0; i < c->nmarkers; i++) {
        ph_str(&h, c->markers[i].name);
        ph_f64(&h, c->markers[i].at.x);
        ph_f64(&h, c->markers[i].at.y);
        ph_f64(&h, c->markers[i].at.z);
        ph_f64(&h, c->markers[i].dir.x);
        ph_f64(&h, c->markers[i].dir.y);
        ph_f64(&h, c->markers[i].dir.z);
    }
    for (i = 0; i < 16; i++) r->hash[i] = hexd[(h.h >> (60 - 4 * i)) & 15];
    r->hash[16] = 0;
    return r->hash;
}

/* ------------------------------------------------------------------ triangles with split normals */


void plob_result_tris(plob_result *r, plob_tris *o) {
    mesh *m = &r->c.m;
    pl_arena *A = &r->out;
    if (!r->tris_built) {
        v3 *cn = PL_NEW(A, v3, m->nc + 1);
        int *cmap = PL_NEW(A, int, m->nc + 1);
        int ntris = 0, f, k, nv = 0;
        int *tri, *tface;
        double *pos, *nor, *uv;
        int *src;
        int *head = PL_NEW(A, int, m->nv + 1), *nextv = PL_NEW(A, int, m->nc + 1);
        corner_normals(m, A, cn);
        /* unique (vertex, normal, uv) in corner order; candidates kept in a list per source vertex */
        for (f = 0; f < m->nv; f++) head[f] = -1;
        pos = PL_NEW(A, double, 3 * m->nc + 3);
        nor = PL_NEW(A, double, 3 * m->nc + 3);
        uv = PL_NEW(A, double, 2 * m->nc + 2);
        src = PL_NEW(A, int, m->nc + 1);
        for (f = 0; f < m->nf; f++) {
            for (k = 0; k < m->fn[f]; k++) {
                int ci = m->fc[f] + k, v = m->cv[ci], j, found = -1;
                double u0 = 0, u1 = 0;
                if (m->fflags[f] & FF_HAS_UV) {
                    u0 = m->cuv[2 * ci];
                    u1 = m->cuv[2 * ci + 1];
                }
                for (j = head[v]; j >= 0; j = nextv[j])
                    if (nor[3 * j] == cn[ci].x && nor[3 * j + 1] == cn[ci].y && nor[3 * j + 2] == cn[ci].z &&
                        uv[2 * j] == u0 && uv[2 * j + 1] == u1) {
                        found = j;
                        break;
                    }
                if (found < 0) {
                    found = nv++;
                    src[found] = v;
                    pos[3 * found] = m->co[v].x;
                    pos[3 * found + 1] = m->co[v].y;
                    pos[3 * found + 2] = m->co[v].z;
                    nor[3 * found] = cn[ci].x;
                    nor[3 * found + 1] = cn[ci].y;
                    nor[3 * found + 2] = cn[ci].z;
                    uv[2 * found] = u0;
                    uv[2 * found + 1] = u1;
                    nextv[found] = head[v];
                    head[v] = found;
                }
                cmap[ci] = found;
            }
            ntris += m->fn[f] - 2;
        }
        tri = PL_NEW(A, int, 3 * ntris + 3);
        tface = PL_NEW(A, int, ntris + 1);
        ntris = 0;
        for (f = 0; f < m->nf; f++) {
            int *loc = PL_NEW(A, int, 3 * m->fn[f]);
            int nt = triangulate_face(m, f, loc, A), t;
            for (t = 0; t < nt; t++) {
                tri[3 * ntris] = cmap[m->fc[f] + loc[3 * t]];
                tri[3 * ntris + 1] = cmap[m->fc[f] + loc[3 * t + 1]];
                tri[3 * ntris + 2] = cmap[m->fc[f] + loc[3 * t + 2]];
                tface[ntris] = f;
                ntris++;
            }
        }
        r->tris.nverts = nv;
        r->tris.positions = pos;
        r->tris.normals = nor;
        r->tris.uvs = uv;
        r->tris.source_vert = src;
        r->tris.ntris = ntris;
        r->tris.indices = tri;
        r->tris.tri_face = tface;
        r->tris_built = 1;
    }
    *o = r->tris;
}
