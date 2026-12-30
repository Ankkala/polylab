/* UV operations (spec/operations.md, "UVs") and the bake declaration.
 *
 * UVs are normalized texture coordinates: u to the right, v DOWN, (0, 0) at the image's top-left
 * corner. World-space projections measure the surface in meters, in a 2D basis (s right, t up as
 * seen from outside), and divide by the face's texture tile (meters per repeat):
 *     u = s / tile_u * scale + offset_u,   v = -t / tile_v * scale + offset_v
 * so a texture reads upright and unmirrored from outside and repeats at its real size. */
#include "ops.h"
#include "topo.h"

#include <stdio.h>

/* ------------------------------------------------------------------ bases and helpers */

/* Planar basis for a unit normal: t is world up (+z; +y for faces looking along z) with the
 * normal's component removed, s = t x n (to the right, seen from outside). */
static void planar_basis(v3 n, v3 *s, v3 *t) {
    v3 up = dm_abs(n.z) > 0.999 ? V3(0, n.z >= 0 ? 1 : -1, 0) : V3(0, 0, 1);
    *t = v3_norm(v3_sub(up, v3_scale(n, v3_dot(up, n))));
    *s = v3_cross(*t, n);
}

/* Box basis: the face's dominant axis (z, then y, then x on ties) picks the plane. */
static void box_basis(v3 n, v3 *s, v3 *t) {
    double ax = dm_abs(n.x), ay = dm_abs(n.y), az = dm_abs(n.z);
    if (az >= ax && az >= ay) {
        *s = V3(n.z >= 0 ? 1 : -1, 0, 0);
        *t = V3(0, 1, 0);
    } else if (ay >= ax) {
        *s = V3(n.y >= 0 ? -1 : 1, 0, 0);
        *t = V3(0, 0, 1);
    } else {
        *s = V3(0, n.x >= 0 ? 1 : -1, 0);
        *t = V3(0, 0, 1);
    }
}

/* Project face f with basis (s, t) through the meters -> UV mapping above. */
static void project_face(pl_ctx *c, int f, v3 s, v3 t, double scale, double ou, double ov) {
    mesh *m = &c->m;
    double tu, tv;
    int k;
    pl_face_tile(c, m, f, &tu, &tv);
    for (k = 0; k < m->fn[f]; k++) {
        v3 p = m->co[mesh_fv(m, f, k)];
        m->cuv[2 * (m->fc[f] + k)] = v3_dot(p, s) / tu * scale + ou;
        m->cuv[2 * (m->fc[f] + k + 0) + 1] = -v3_dot(p, t) / tv * scale + ov;
    }
    m->fflags[f] |= FF_HAS_UV;
}

static void need_uvs(pl_ctx *c, const char *what, const ivec *fs) {
    int i;
    for (i = 0; i < fs->n; i++)
        if (!(c->m.fflags[fs->a[i]] & FF_HAS_UV))
            pl_fail(c, "uv-missing", "%s: a selected face has no UVs yet (project or unwrap first)", what);
}

static ivec uv_faces(pl_ctx *c, const char *what) {
    ivec fs = need_faces(c, what);
    need_uvs(c, what, &fs);
    return fs;
}

static void uv_bounds(pl_ctx *c, const int *fs, int n, double *lo, double *hi) {
    mesh *m = &c->m;
    int i, k, first = 1;
    for (i = 0; i < n; i++)
        for (k = 0; k < m->fn[fs[i]]; k++) {
            const double *uv = m->cuv + 2 * (m->fc[fs[i]] + k);
            int a;
            for (a = 0; a < 2; a++) {
                if (first || uv[a] < lo[a]) lo[a] = uv[a];
                if (first || uv[a] > hi[a]) hi[a] = uv[a];
            }
            first = 0;
        }
}

/* `center: [u, v]`: move the faces' UVs so their bounding box is centered there. */
static void uv_center(pl_ctx *c, const ivec *fs) {
    mesh *m = &c->m;
    const value *cv = opt(c, "center");
    double lo[2] = {0, 0}, hi[2] = {0, 0}, du, dv;
    int i, k;
    if (!cv) return;
    uv_bounds(c, fs->a, fs->n, lo, hi);
    du = cv->u.l->items[0].u.n - (lo[0] + hi[0]) / 2;
    dv = cv->u.l->items[1].u.n - (lo[1] + hi[1]) / 2;
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < m->fn[fs->a[i]]; k++) {
            int ci = m->fc[fs->a[i]] + k;
            m->cuv[2 * ci] += du;
            m->cuv[2 * ci + 1] += dv;
        }
}

/* The texture of the first selected face's material (for pixel units), or -1. */
static int faces_texture(pl_ctx *c, const ivec *fs) {
    return fs->n ? c->matdefs[c->m.fmat[fs->a[0]]].texture : -1;
}

/* Target region in normalized UV: `pixels: [x0, y0, x1, y1]` (needs the texture's size),
 * `rect: [u0, v0, u1, v1]`, or the whole texture. Also returns the texture size in pixels used
 * for margins and texel density (1024 x 1024 when unknown). */
static void target_region(pl_ctx *c, const ivec *fs, double *r, double *tw, double *th, int need) {
    const value *px = opt(c, "pixels"), *rc = opt(c, "rect");
    int t = faces_texture(c, fs), i;
    *tw = *th = 1024;
    if (t >= 0 && c->textures[t].w) {
        *tw = c->textures[t].w;
        *th = c->textures[t].h;
    }
    if (px && rc) pl_fail(c, "arguments", "give either pixels: or rect:, not both");
    if (px) {
        if (t < 0 || !c->textures[t].w)
            pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
        r[0] = px->u.l->items[0].u.n / *tw;
        r[1] = px->u.l->items[1].u.n / *th;
        r[2] = px->u.l->items[2].u.n / *tw;
        r[3] = px->u.l->items[3].u.n / *th;
    } else if (rc) {
        for (i = 0; i < 4; i++) r[i] = rc->u.l->items[i].u.n;
    } else if (need) {
        pl_fail(c, "arguments", "give the target as pixels: [x0, y0, x1, y1] or rect: [u0, v0, u1, v1]");
    } else {
        r[0] = r[1] = 0;
        r[2] = r[3] = 1;
    }
    if (!(r[2] > r[0] && r[3] > r[1])) pl_fail(c, "arguments", "the target rectangle is empty (x1 must exceed x0, y1 y0)");
}

/* Rotate UV points by k quarter turns clockwise as seen in the image (v down):
 * (u, v) -> (-v, u) per turn (exact). */
static void quarter_turns(double *u, double *v, int k) {
    int i;
    for (i = 0; i < (k % 4 + 4) % 4; i++) {
        double t = *u;
        *u = -*v;
        *v = t;
    }
}

/* ------------------------------------------------------------------ projections */

void op_uv_box(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.box");
    double sc = opt_num(c, "scale", 1);
    const value *off = opt(c, "offset");
    const char *along = opt_str(c, "along", NULL);
    double ou = off ? off->u.l->items[0].u.n : 0, ov = off ? off->u.l->items[1].u.n : 0;
    int i, k;
    for (i = 0; i < fs.n; i++) {
        v3 s, t, n = mesh_face_normal(m, fs.a[i]);
        box_basis(n, &s, &t);
        if (along) {
            /* s along the requested world axis when it lies in the face's projection plane */
            double ax = dm_abs(n.x), ay = dm_abs(n.y), az = dm_abs(n.z);
            int dom = (az >= ax && az >= ay) ? 2 : (ay >= ax ? 1 : 0), want = -1;
            if (!strcmp(along, "long")) {
                int a0 = (dom + 1) % 3, a1 = (dom + 2) % 3;
                double lo0 = 0, hi0 = 0, lo1 = 0, hi1 = 0;
                for (k = 0; k < m->fn[fs.a[i]]; k++) {
                    v3 p = m->co[mesh_fv(m, fs.a[i], k)];
                    double p0 = v3_comp(p, a0), p1 = v3_comp(p, a1);
                    if (!k || p0 < lo0) lo0 = p0;
                    if (!k || p0 > hi0) hi0 = p0;
                    if (!k || p1 < lo1) lo1 = p1;
                    if (!k || p1 > hi1) hi1 = p1;
                }
                want = (hi1 - lo1) > (hi0 - lo0) ? a1 : a0;
                if ((hi1 - lo1) == (hi0 - lo0)) want = -1;
            } else want = along[0] - 'x';
            if (want >= 0 && want != dom) {
                v3 nd = V3(0, 0, 0);
                v3_setcomp(&nd, dom, v3_comp(n, dom) >= 0 ? 1 : -1);
                s = V3(0, 0, 0);
                v3_setcomp(&s, want, 1);
                t = v3_cross(nd, s);
            }
        }
        project_face(c, fs.a[i], s, t, sc, ou, ov);
    }
    uv_center(c, &fs);
}

void op_uv_planar(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = need_faces(c, "uv.planar");
    double sc = opt_num(c, "scale", 1);
    const value *off = opt(c, "offset"), *nv = opt(c, "normal");
    double ou = off ? off->u.l->items[0].u.n : 0, ov = off ? off->u.l->items[1].u.n : 0;
    v3 n, s, t;
    int i;
    n = nv ? av_dir(nv) : region_normal(&c->m, fs.a, fs.n);
    if (v3_len2(n) == 0) n = V3(0, 0, 1);
    if (opt(c, "along")) {
        v3 ax = av_dir(opt(c, "along"));
        s = v3_norm(v3_sub(ax, v3_scale(n, v3_dot(ax, n))));
        if (v3_len2(s) == 0) pl_fail(c, "arguments", "uv.planar: 'along' is perpendicular to the projection plane");
        t = v3_cross(n, s);
    } else planar_basis(n, &s, &t);
    for (i = 0; i < fs.n; i++) project_face(c, fs.a[i], s, t, sc, ou, ov);
    uv_center(c, &fs);
}

void op_uv_cylinder(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.cylinder");
    int axis = opt(c, "axis") ? av_axis(opt(c, "axis")) : 2, i, k;
    v3 ctr = opt_vec3(c, "center", V3(0, 0, 0));
    double radius = opt_num(c, "radius", 0);
    if (!opt(c, "center")) {
        ivec vs = sel_vert_list(m, &c->scratch);
        ctr = sel_pivot_point(c, "median", vs.a, vs.n);
    }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i];
        double tu, tv, ref;
        v3 fc = v3_sub(mesh_face_center(m, f), ctr);
        pl_face_tile(c, m, f, &tu, &tv);
        /* the face center's angle picks the branch; corners unwrap continuously around it */
        if (axis == 2) ref = dm_atan2d(fc.y, fc.x);
        else if (axis == 0) ref = dm_atan2d(fc.z, fc.y);
        else ref = dm_atan2d(fc.x, fc.z);
        for (k = 0; k < m->fn[f]; k++) {
            v3 p = v3_sub(m->co[mesh_fv(m, f, k)], ctr);
            double ang, h, r;
            if (axis == 2) { ang = dm_atan2d(p.y, p.x); h = p.z; r = dm_hypot(p.x, p.y); }
            else if (axis == 0) { ang = dm_atan2d(p.z, p.y); h = p.x; r = dm_hypot(p.y, p.z); }
            else { ang = dm_atan2d(p.x, p.z); h = p.y; r = dm_hypot(p.z, p.x); }
            if (ang - ref > 180) ang -= 360;
            if (ang - ref < -180) ang += 360;
            if (radius > 0) r = radius;
            m->cuv[2 * (m->fc[f] + k)] = ang / 360 * (2 * 3.141592653589793 * r) / tu;
            m->cuv[2 * (m->fc[f] + k) + 1] = -h / tv;
        }
        m->fflags[f] |= FF_HAS_UV;
    }
}

/* ------------------------------------------------------------------ transforms of UVs */

/* x, or the whole number it is but for rounding: u * W of a UV put on a pixel */
static double whole(double x) {
    double r = dm_floor(x + 0.5);
    return dm_abs(x - r) <= 1e-9 ? r : x;
}

void op_uv_move(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.move");
    const value *off = opt(c, "offset"), *px = opt(c, "pixels");
    mesh *m = &c->m;
    double du, dv, *at;
    uint8_t *move;
    int i, k, n = 0;
    if (!off == !px) pl_fail(c, "arguments", "uv.move needs its offset or pixels:, not both");
    du = (off ? off : px)->u.l->items[0].u.n;
    dv = (off ? off : px)->u.l->items[1].u.n;
    for (i = 0; i < fs.n; i++) n += m->fn[fs.a[i]];
    at = PL_NEW(&c->scratch, double, 2 * n + 1);
    move = PL_NEW(&c->scratch, uint8_t, n + 1);
    for (i = 0, n = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        if (px && (tx < 0 || !c->textures[tx].w))
            pl_fail(c, "arguments", "uv.move pixels: needs the faces' material to have a texture with a declared size");
        for (k = 0; k < m->fn[f]; k++, n++) {
            const double *uv = &m->cuv[2 * (m->fc[f] + k)];
            at[2 * n] = px ? whole(uv[0] * c->textures[tx].w) : uv[0];
            at[2 * n + 1] = px ? whole(uv[1] * c->textures[tx].h) : uv[1];
            move[n] = 1;
        }
    }
    pl_run_where(c, 0, move, n, at);
    for (i = 0, n = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        for (k = 0; k < m->fn[f]; k++, n++) {
            double *uv = &m->cuv[2 * (m->fc[f] + k)];
            if (!move[n]) continue;
            uv[0] += px ? du / c->textures[tx].w : du;
            uv[1] += px ? dv / c->textures[tx].h : dv;
        }
    }
}

/* uv.scale and uv.rotate: every corner's (u, v) becomes (u, v) times the matrix, about the image's top-left
 * corner, or with pivot 'bounds' about the middle of the faces' UV bounds, each face's own with individual */
static void uv_turn(pl_ctx *c, ivec fs, double muu, double muv, double mvu, double mvv) {
    mesh *m = &c->m;
    int own = opt_bool(c, "individual", 0), about = !strcmp(opt_str(c, "pivot", own ? "bounds" : "origin"), "bounds"), i, k, j, i1;
    if (own && !about) pl_fail(c, "arguments", "individual: turns each face about its own middle");
    for (i = 0; i < fs.n; i = i1) {
        double lo[2], hi[2], mid[2];
        i1 = own ? i + 1 : fs.n;
        for (j = i; j < i1 && about; j++)
            for (k = 0; k < 2 * m->fn[fs.a[j]]; k++) {
                double x = m->cuv[2 * m->fc[fs.a[j]] + k];
                if ((j == i && k < 2) || x < lo[k % 2]) lo[k % 2] = x;
                if ((j == i && k < 2) || x > hi[k % 2]) hi[k % 2] = x;
            }
        for (k = 0; k < 2 && about; k++) mid[k] = (lo[k] + hi[k]) * 0.5;
        for (j = i; j < i1; j++)
            for (k = 0; k < m->fn[fs.a[j]]; k++) {
                double *uv = &m->cuv[2 * (m->fc[fs.a[j]] + k)], u = about ? uv[0] - mid[0] : uv[0], v = about ? uv[1] - mid[1] : uv[1];
                uv[0] = muv == 0 ? u * muu : u * muu + v * muv; /* a scale stays one product: 0 keeps its sign */
                uv[1] = mvu == 0 ? v * mvv : u * mvu + v * mvv;
                if (about) {
                    uv[0] += mid[0];
                    uv[1] += mid[1];
                }
            }
    }
}

void op_uv_scale(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.scale");
    v3 s = opt_num_or_vec(c, "factor", V3(1, 1, 1));
    uv_turn(c, fs, s.x, 0, 0, s.y);
}

void op_uv_rotate(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.rotate");
    double s, co;
    dm_sincosd(opt_num(c, "degrees", 0), &s, &co);
    uv_turn(c, fs, co, -s, s, co); /* clockwise as seen in the image (v points down) */
}

/* uv.snap (spec/operations.md): UVs to a grid of the texture's pixels. The 1e-9 makes what is half (or
 * whole) in the numbers written so, whichever side its binary64 value is on. */
void op_uv_snap(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = uv_faces(c, "uv.snap");
    double step = opt_num(c, "pixels", 1);
    int down = !strcmp(opt_str(c, "round", "nearest"), "down"), i, k;
    if (!(step > 0)) pl_fail(c, "arguments", "uv.snap: pixels: must be greater than 0");
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        if (tx < 0 || !c->textures[tx].w)
            pl_fail(c, "arguments", "uv.snap needs the faces' material to have a texture with a declared size");
        for (k = 0; k < 2 * m->fn[f]; k++) {
            double *uv = &m->cuv[2 * m->fc[f] + k], size = k % 2 ? c->textures[tx].h : c->textures[tx].w, x = *uv * size / step, s;
            if (down) s = dm_floor(x + 1e-9);
            else {
                s = dm_floor(dm_abs(x) + 0.5 + 1e-9);
                if (x < 0) s = -s;
            }
            *uv = s * step / size;
        }
    }
}

/* ------------------------------------------------------------------ fitting into a region */

/* The UVs of the faces fs, together, onto the rectangle r of the texture (u0, v0, u1, v1; reversed, they
 * mirror): projected first when planar, then turned, then their bounds stretched to fill it exactly. */
static void fit_faces(pl_ctx *c, const ivec *fs, const double *r, int planar) {
    mesh *m = &c->m;
    const char *flip = opt_str(c, "flip", "none");
    int rot = opt_int(c, "rotate", 0), i, k;
    double lo[2], hi[2];
    if (planar) {
        v3 n = region_normal(m, fs->a, fs->n), s, t;
        if (v3_len2(n) == 0) n = V3(0, 0, 1);
        planar_basis(n, &s, &t);
        for (i = 0; i < fs->n; i++) project_face(c, fs->a[i], s, t, 1, 0, 0);
    }
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < m->fn[fs->a[i]]; k++) {
            double *uv = m->cuv + 2 * (m->fc[fs->a[i]] + k);
            if (!strcmp(flip, "u")) uv[0] = -uv[0];
            if (!strcmp(flip, "v")) uv[1] = -uv[1];
            quarter_turns(&uv[0], &uv[1], rot / 90);
        }
    uv_bounds(c, fs->a, fs->n, lo, hi);
    if (!(hi[0] > lo[0] && hi[1] > lo[1])) pl_fail(c, "topology", "uv.fit: the faces' UVs have no extent to fit (flat along u or v)");
    for (i = 0; i < fs->n; i++)
        for (k = 0; k < m->fn[fs->a[i]]; k++) {
            double *uv = m->cuv + 2 * (m->fc[fs->a[i]] + k);
            uv[0] = r[0] + (uv[0] - lo[0]) / (hi[0] - lo[0]) * (r[2] - r[0]);
            uv[1] = r[1] + (uv[1] - lo[1]) / (hi[1] - lo[1]) * (r[3] - r[1]);
        }
}

/* uv.fit (spec/operations.md): the selected faces together onto one rectangle of the texture, or each
 * onto its own of a list. */
/* The faces a step maps: the selected ones, or with near: those nearest its points, of the selected ones if
 * faces are selected. *item is which of a list's values each gets: a value for every face, or every point. */
static ivec mapped_faces(pl_ctx *c, const char *op, const value *list, const char *values, int **item) {
    const value *near = opt(c, "near");
    int many = list->u.l->n > 1, i;
    ivec fs, of;
    if (!near) {
        fs = need_faces(c, op);
        if (many) check_each(c, op, list, fs.n, values, "faces");
        *item = PL_NEW(&c->scratch, int, fs.n + 1);
        for (i = 0; i < fs.n && many; i++) (*item)[i] = i;
        return fs;
    }
    if (many && list->u.l->n != near->u.l->n) pl_fail(c, "arguments", "%s: %d %s for %d points of near:", op, list->u.l->n, values, near->u.l->n);
    fs = c->m.selkind == K_FACE && sel_count(&c->m) > 0 ? need_faces(c, op) : pl_all_faces(c);
    fs = pl_near_each(c, op, K_FACE, &fs, near, &of);
    if (!many) memset(of.a, 0, sizeof *of.a * (size_t)of.n);
    *item = of.a;
    c->uv_near = fs;
    return fs;
}

void op_uv_fit(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs;
    const value *px = opt(c, "pixels"), *rc = opt(c, "rect"), *list = px ? px : rc;
    int planar = !strcmp(opt_str(c, "project", "planar"), "planar"), i, k, each, *item;
    if (opt_int(c, "rotate", 0) % 90) pl_fail(c, "arguments", "rotate: is a multiple of 90 degrees");
    if (px && rc) pl_fail(c, "arguments", "give either pixels: or rect:, not both");
    if (!list) pl_fail(c, "arguments", "give the target as pixels: [x0, y0, x1, y1] or rect: [u0, v0, u1, v1]");
    fs = mapped_faces(c, "uv.fit", list, "rectangles", &item);
    if (!planar) need_uvs(c, "uv.fit", &fs);
    each = list->u.l->n > 1 || opt_bool(c, "individual", 0);
    for (i = 0; i < (each ? fs.n : 1); i++) {
        const value *to = &list->u.l->items[item[i]];
        ivec one = fs;
        double r[4], size[2] = {1, 1};
        if (each) {
            one.a = fs.a + i;
            one.n = 1;
        }
        if (px) {
            int tx = faces_texture(c, &one);
            if (tx < 0 || !c->textures[tx].w)
                pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
            size[0] = c->textures[tx].w;
            size[1] = c->textures[tx].h;
        }
        for (k = 0; k < 4; k++) r[k] = to->u.l->items[k].u.n / size[k % 2];
        if (r[0] == r[2] || r[1] == r[3]) pl_fail(c, "arguments", "uv.fit: the target rectangle is empty");
        fit_faces(c, &one, r, planar);
    }
}

/* ------------------------------------------------------------------ exact UVs */

/* 2D cross product a x b */
static double cr2(double ax, double ay, double bx, double by) { return ax * by - ay * bx; }

/* The (s, t) of 2D point h (relative to p0) on the bilinear patch p0 + s*e + t*f + s*t*g, by the
 * standard inverse: t from k2 t^2 + k1 t + k0 = 0 (the root nearest the patch), then s. */
static void inv_bilinear(const double *e, const double *f, const double *g, const double *h, double *s, double *t) {
    double k2 = cr2(g[0], g[1], f[0], f[1]);
    double k1 = cr2(e[0], e[1], f[0], f[1]) + cr2(h[0], h[1], g[0], g[1]);
    double k0 = cr2(h[0], h[1], e[0], e[1]);
    double tv, dx, dy;
    if (dm_abs(k2) < 1e-12 * (dm_abs(k1) + 1e-300)) {
        tv = k1 != 0 ? -k0 / k1 : 0;
    } else {
        double w = k1 * k1 - 4 * k0 * k2, t1, t2;
        if (w < 0) w = 0;
        w = dm_sqrt(w);
        t1 = (-k1 - w) / (2 * k2);
        t2 = (-k1 + w) / (2 * k2);
        /* the root inside 0..1, else the nearer one to it */
        {
            double d1 = t1 < 0 ? -t1 : t1 > 1 ? t1 - 1 : 0, d2 = t2 < 0 ? -t2 : t2 > 1 ? t2 - 1 : 0;
            tv = d1 <= d2 ? t1 : t2;
        }
    }
    dx = e[0] + g[0] * tv;
    dy = e[1] + g[1] * tv;
    if (dm_abs(dx) >= dm_abs(dy)) *s = dx != 0 ? (h[0] - f[0] * tv) / dx : 0;
    else *s = (h[1] - f[1] * tv) / dy;
    *t = tv;
}

/* The faces fs, which are the polygon P of n corners (within tol, else the step fails), start at the
 * corner at P[0] and are fans from it. */
static void start_as_reference(pl_ctx *c, const ivec *fs, const v3 *P, int n, double tol) {
    mesh *m = &c->m;
    int *start = PL_NEW(&c->scratch, int, fs->n + 1), i, j, k;
    for (i = 0; i < fs->n; i++) {
        int f = fs->a[i], used[16] = {0}, same = m->fn[f] == n;
        for (k = 0; k < n && same; k++) {
            v3 p = m->co[mesh_fv(m, f, k)];
            for (j = 0; j < n; j++) {
                v3 d = v3_sub(p, P[j]);
                if (!used[j] && dm_abs(d.x) <= tol && dm_abs(d.y) <= tol && dm_abs(d.z) <= tol) break;
            }
            if (j == n) same = 0;
            else used[j] = 1;
            if (j == 0) start[i] = k;
        }
        if (!same) {
            plob_diag *d = pl_diag(c, PLOB_ERROR, "arguments", "uv.set fan: a selected face isn't the reference polygon (it has other corners)");
            pl_diag_elems(c, d, K_FACE, &f, 1);
            longjmp(c->jb, 1);
        }
    }
    set_fans(c, fs, start, 1);
}

/* Map faces like a reference polygon: `at` is the reference polygon (3 or 4 corners, in order
 * around it), `pixels` (in the texture of each face's material, which needs a declared size) or
 * `uv` its corners' UVs. Every corner of every selected face takes the UV of the same place on
 * the reference polygon: barycentric for a triangle, inverse bilinear for a quad (so a vertex on a
 * reference edge gets exactly that edge's interpolation). A corner within `tol` of a reference
 * corner (each coordinate) takes that corner's UV exactly. This reproduces hand-made mappings,
 * e.g. remaking a model on its original texture page, whatever the new topology. With `fan: true`
 * the faces are the reference polygon itself: they start at its first corner and are triangulated
 * from it. */
void op_uv_set(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.set");
    const value *at = opt(c, "at"), *px = opt(c, "pixels"), *uvv = opt(c, "uv"), *list;
    double tol = opt_num(c, "tol", 0.001);
    int n = at->u.l->n, i, k, j;
    v3 P[16], nrm, s, t;
    double q[16][2], ref_uv[16][2];
    if (!px == !uvv) pl_fail(c, "arguments", "give the UVs as pixels: or as uv: (one of them)");
    list = px ? px : uvv;
    if (n < 3 || n > 16) pl_fail(c, "arguments", "uv.set takes a reference polygon of 3 to 16 corners");
    if (list->u.l->n != n) pl_fail(c, "arguments", "uv.set needs as many UVs (%d) as corners (%d)", list->u.l->n, n);
    if (!(tol >= 0)) pl_fail(c, "arguments", "tol can't be negative");
    for (j = 0; j < n; j++) P[j] = av_vec3(&at->u.l->items[j]);
    nrm = v3_norm(newell_of(P, n));
    if (v3_len2(nrm) == 0) pl_fail(c, "arguments", "uv.set: the reference polygon has no area");
    if (opt_bool(c, "fan", 0)) start_as_reference(c, &fs, P, n, tol);
    planar_basis(nrm, &s, &t);
    for (j = 0; j < n; j++) {
        v3 d = v3_sub(P[j], P[0]);
        q[j][0] = v3_dot(d, s);
        q[j][1] = v3_dot(d, t);
    }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        double tw = 1, th = 1;
        if (px) {
            if (tx < 0 || !c->textures[tx].w)
                pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
            tw = c->textures[tx].w;
            th = c->textures[tx].h;
        }
        for (j = 0; j < n; j++) {
            ref_uv[j][0] = list->u.l->items[j].u.l->items[0].u.n / tw;
            ref_uv[j][1] = list->u.l->items[j].u.l->items[1].u.n / th;
        }
        for (k = 0; k < m->fn[f]; k++) {
            v3 p = m->co[mesh_fv(m, f, k)], d;
            double h[2], uvo[2];
            int hit = -1;
            for (j = 0; j < n && hit < 0; j++) {
                v3 dd = v3_sub(p, P[j]);
                if (dm_abs(dd.x) <= tol && dm_abs(dd.y) <= tol && dm_abs(dd.z) <= tol) hit = j;
            }
            if (hit >= 0) {
                uvo[0] = ref_uv[hit][0];
                uvo[1] = ref_uv[hit][1];
            } else {
                d = v3_sub(p, P[0]);
                h[0] = v3_dot(d, s);
                h[1] = v3_dot(d, t);
                if (n == 3) {
                    /* barycentric in the reference plane */
                    double det = cr2(q[1][0], q[1][1], q[2][0], q[2][1]);
                    double b1 = cr2(h[0], h[1], q[2][0], q[2][1]) / det, b2 = cr2(q[1][0], q[1][1], h[0], h[1]) / det;
                    uvo[0] = ref_uv[0][0] + (ref_uv[1][0] - ref_uv[0][0]) * b1 + (ref_uv[2][0] - ref_uv[0][0]) * b2;
                    uvo[1] = ref_uv[0][1] + (ref_uv[1][1] - ref_uv[0][1]) * b1 + (ref_uv[2][1] - ref_uv[0][1]) * b2;
                } else if (n > 4) {
                    /* the fan triangles (0, j, j + 1), each mapped affinely: the first that contains h,
                     * else the one it is least outside of */
                    int best = 1, tri;
                    double bestv = -1e300, b1 = 0, b2 = 0;
                    for (tri = 1; tri + 1 < n; tri++) {
                        double qa[2] = {q[tri][0], q[tri][1]}, qb[2] = {q[tri + 1][0], q[tri + 1][1]};
                        double det = cr2(qa[0], qa[1], qb[0], qb[1]), c1, c2, worst;
                        if (det == 0) continue;
                        c1 = cr2(h[0], h[1], qb[0], qb[1]) / det;
                        c2 = cr2(qa[0], qa[1], h[0], h[1]) / det;
                        worst = dm_min(dm_min(c1, c2), 1 - c1 - c2);
                        if (worst > bestv) {
                            bestv = worst;
                            best = tri;
                            b1 = c1;
                            b2 = c2;
                        }
                        if (worst >= -1e-9) break;
                    }
                    for (j = 0; j < 2; j++)
                        uvo[j] = ref_uv[0][j] + (ref_uv[best][j] - ref_uv[0][j]) * b1 + (ref_uv[best + 1][j] - ref_uv[0][j]) * b2;
                } else {
                    double e[2], ff[2], gg[2], sv, tv;
                    e[0] = q[1][0];
                    e[1] = q[1][1];
                    ff[0] = q[3][0];
                    ff[1] = q[3][1];
                    gg[0] = -q[1][0] + q[2][0] - q[3][0];
                    gg[1] = -q[1][1] + q[2][1] - q[3][1];
                    inv_bilinear(e, ff, gg, h, &sv, &tv);
                    for (j = 0; j < 2; j++)
                        uvo[j] = ref_uv[0][j] + (ref_uv[1][j] - ref_uv[0][j]) * sv + (ref_uv[3][j] - ref_uv[0][j]) * tv +
                                 (ref_uv[0][j] - ref_uv[1][j] + ref_uv[2][j] - ref_uv[3][j]) * (sv * tv);
                }
            }
            m->cuv[2 * (m->fc[f] + k)] = uvo[0];
            m->cuv[2 * (m->fc[f] + k) + 1] = uvo[1];
        }
        m->fflags[f] |= FF_HAS_UV;
    }
}

/* uv.reset (spec/operations.md): every face shows the same picture, or each its own of a list, laid on
 * it corner by corner from its first corner. */
void op_uv_reset(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs;
    const value *px = opt(c, "pixels"), *uvv = opt(c, "uv"), *list;
    int i, k, n, *item;
    if (!px == !uvv) pl_fail(c, "arguments", "give the picture's outline as pixels: or as uv: (one of them)");
    list = px ? px : uvv;
    fs = mapped_faces(c, "uv.reset", list, "outlines", &item);
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        const value *outline = &list->u.l->items[item[i]];
        double tw = 1, th = 1;
        n = outline->u.l->n;
        if (n < 3 || n > 16) pl_fail(c, "arguments", "uv.reset takes an outline of 3 to 16 points");
        if (m->fn[f] != n) {
            plob_diag *d = pl_diag(c, PLOB_ERROR, "arguments", "uv.reset: a selected face has %d corners, its outline %d points", m->fn[f], n);
            pl_diag_elems(c, d, K_FACE, &f, 1);
            longjmp(c->jb, 1);
        }
        if (px) {
            if (tx < 0 || !c->textures[tx].w)
                pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
            tw = c->textures[tx].w;
            th = c->textures[tx].h;
        }
        for (k = 0; k < n; k++) {
            const value *q = &outline->u.l->items[k];
            m->cuv[2 * (m->fc[f] + k)] = q->u.l->items[0].u.n / tw;
            m->cuv[2 * (m->fc[f] + k) + 1] = q->u.l->items[1].u.n / th;
        }
        m->fflags[f] |= FF_HAS_UV;
    }
    if (opt_bool(c, "fan", 0)) set_fans(c, &fs, NULL, 1);
}

/* ------------------------------------------------------------------ islands and packing */

/* UV islands among the faces: faces joined by an edge whose two corners have the same UVs in
 * both faces. island_of is sized m->nf; islands are numbered by their lowest face. */
static int uv_islands(pl_ctx *c, const ivec *fs, int **island_of) {
    mesh *m = &c->m;
    int *uf = PL_NEW(&c->scratch, int, m->nf + 1), *id = PL_NEW(&c->scratch, int, m->nf + 1), i, e, n = 0;
    uint8_t *in = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    mesh_adj(m);
    for (i = 0; i < m->nf; i++) {
        uf[i] = i;
        id[i] = -1;
    }
    for (i = 0; i < fs->n; i++) in[fs->a[i]] = 1;
    for (e = 0; e < m->ne; e++) {
        int f0, f1, a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1], same = 1, t;
        if (mesh_edge_nfaces(m, e) != 2) continue;
        f0 = m->ef[m->ef_off[e]];
        f1 = m->ef[m->ef_off[e] + 1];
        if (!in[f0] || !in[f1]) continue;
        if (mesh_edge_flags(m, a0, b0) & EA_SEAM) continue;
        for (t = 0; t < 2 && same; t++) {
            int v = t ? b0 : a0;
            const double *p = m->cuv + 2 * (m->fc[f0] + mesh_face_corner(m, f0, v));
            const double *q = m->cuv + 2 * (m->fc[f1] + mesh_face_corner(m, f1, v));
            same = p[0] == q[0] && p[1] == q[1];
        }
        if (same) {
            int r0 = f0, r1 = f1;
            while (uf[r0] != r0) r0 = uf[r0];
            while (uf[r1] != r1) r1 = uf[r1];
            if (r0 < r1) uf[r1] = r0;
            else if (r1 < r0) uf[r0] = r1;
        }
    }
    for (i = 0; i < fs->n; i++) {
        int f = fs->a[i], r = f;
        while (uf[r] != r) r = uf[r];
        if (id[r] < 0) id[r] = n++;
        id[f] = id[r];
    }
    *island_of = id;
    return n;
}

typedef struct island {
    int index;
    int instance_of;      /* an earlier island with exactly the same UVs (shared texels), or -1 */
    ivec faces;
    double lo[2], hi[2];  /* bounds after an optional quarter turn */
    int turned;
    double x, y;          /* placement in pixels within the region */
} island;

typedef struct pack_ctx {
    const island *isl;
} pack_ctx;

static int cmp_island_height(const void *ctx, int a, int b) {
    const island *s = ((const pack_ctx *)ctx)->isl;
    double ha = s[a].hi[1] - s[a].lo[1], hb = s[b].hi[1] - s[b].lo[1];
    return ha > hb ? -1 : ha < hb;
}

/* Shelf packing at `scale` pixels per UV unit: rows left to right, top to bottom, islands
 * taller first, `margin` pixels around each. Returns 1 when everything fits in W x H. */
static int shelf(island *isl, const int *order, int n, double scale, double margin, double W, double H, int place) {
    double x = margin, y = margin, rowh = 0;
    int i;
    for (i = 0; i < n; i++) {
        island *s = &isl[order[i]];
        double w = (s->hi[0] - s->lo[0]) * scale, h = (s->hi[1] - s->lo[1]) * scale;
        if (x + w + margin > W && x > margin) {
            y += rowh + margin;
            x = margin;
            rowh = 0;
        }
        if (x + w + margin > W) return 0;
        if (place) {
            s->x = x;
            s->y = y;
        }
        x += w + margin;
        if (h > rowh) rowh = h;
    }
    return y + rowh + margin <= H;
}

/* The island's corner UVs as a sorted list (u, then v): equal lists mean the same texels. */
typedef struct uvlist {
    int n;
    double *uv;
} uvlist;

static int cmp_uvpair(const void *ctx, int a, int b) {
    const double *uv = (const double *)ctx;
    if (uv[2 * a] != uv[2 * b]) return uv[2 * a] < uv[2 * b] ? -1 : 1;
    if (uv[2 * a + 1] != uv[2 * b + 1]) return uv[2 * a + 1] < uv[2 * b + 1] ? -1 : 1;
    return 0;
}

static uvlist island_uvs(pl_ctx *c, const island *s) {
    mesh *m = &c->m;
    uvlist L;
    double *raw;
    int *ord, i, k, n = 0;
    for (i = 0; i < s->faces.n; i++) n += m->fn[s->faces.a[i]];
    raw = PL_NEW(&c->scratch, double, 2 * n + 2);
    ord = PL_NEW(&c->scratch, int, n + 1);
    n = 0;
    for (i = 0; i < s->faces.n; i++)
        for (k = 0; k < m->fn[s->faces.a[i]]; k++) {
            const double *uv = m->cuv + 2 * (m->fc[s->faces.a[i]] + k);
            raw[2 * n] = uv[0];
            raw[2 * n + 1] = uv[1];
            ord[n] = n;
            n++;
        }
    pl_sort_ints(&c->scratch, ord, n, cmp_uvpair, raw);
    L.n = n;
    L.uv = PL_NEW(&c->scratch, double, 2 * n + 2);
    for (i = 0; i < n; i++) {
        L.uv[2 * i] = raw[2 * ord[i]];
        L.uv[2 * i + 1] = raw[2 * ord[i] + 1];
    }
    return L;
}

/* Pack the islands of the faces into the region (normalized r[0..3]) of a tw x th texture at
 * one texel density. Islands taller than wide are turned a quarter (when `turn`). An island whose
 * UVs equal an earlier island's (mirrored or copied geometry sharing texels) is an instance: it
 * takes no space and gets the same placement. */
static void pack_islands(pl_ctx *c, island *isl, int n, const double *r, double tw, double th, double margin, int turn,
                         int instances) {
    mesh *m = &c->m;
    double W = (r[2] - r[0]) * tw, H = (r[3] - r[1]) * th, lo = 0, hi, maxw = 0, maxh = 0;
    int *order = PL_NEW(&c->scratch, int, n + 1), i, k, it, nprim = 0;
    uvlist *sig = PL_NEW(&c->scratch, uvlist, n + 1);
    pack_ctx pc;
    for (i = 0; i < n; i++) {
        int j;
        isl[i].instance_of = -1;
        sig[i] = island_uvs(c, &isl[i]);
        for (j = 0; j < i && isl[i].instance_of < 0 && instances; j++)
            if (isl[j].instance_of < 0 && sig[j].n == sig[i].n &&
                !memcmp(sig[j].uv, sig[i].uv, sizeof(double) * 2 * (size_t)sig[i].n))
                isl[i].instance_of = j;
    }
    for (i = 0; i < n; i++) {
        island *s = &isl[i];
        s->turned = 0;
        uv_bounds(c, s->faces.a, s->faces.n, s->lo, s->hi);
        if (turn && (s->hi[1] - s->lo[1]) > (s->hi[0] - s->lo[0])) {
            for (k = 0; k < s->faces.n; k++) {
                int f = s->faces.a[k], j;
                for (j = 0; j < m->fn[f]; j++) {
                    double *uv = m->cuv + 2 * (m->fc[f] + j);
                    quarter_turns(&uv[0], &uv[1], 1);
                }
            }
            uv_bounds(c, s->faces.a, s->faces.n, s->lo, s->hi);
            s->turned = 1;
        }
        if (s->instance_of >= 0) continue;
        if (s->hi[0] - s->lo[0] > maxw) maxw = s->hi[0] - s->lo[0];
        if (s->hi[1] - s->lo[1] > maxh) maxh = s->hi[1] - s->lo[1];
        order[nprim++] = i;
    }
    if (!(maxw > 0 || maxh > 0)) pl_fail(c, "topology", "the UV islands have no extent to pack");
    pc.isl = isl;
    pl_sort_ints(&c->scratch, order, nprim, cmp_island_height, &pc);
    hi = maxw > 0 ? (W - 2 * margin) / maxw : (H - 2 * margin) / maxh;
    if (maxh > 0 && (H - 2 * margin) / maxh < hi) hi = (H - 2 * margin) / maxh;
    if (!(hi > 0)) pl_fail(c, "topology", "the region is too small for the margins");
    for (it = 0; it < 64; it++) {
        double mid = (lo + hi) / 2;
        if (shelf(isl, order, nprim, mid, margin, W, H, 0)) lo = mid;
        else hi = mid;
    }
    if (!(lo > 0)) pl_fail(c, "topology", "the UV islands don't fit in the region");
    shelf(isl, order, nprim, lo, margin, W, H, 1);
    for (i = 0; i < n; i++) {
        island *s = &isl[i];
        if (s->instance_of >= 0) {
            s->x = isl[s->instance_of].x;
            s->y = isl[s->instance_of].y;
        }
        for (k = 0; k < s->faces.n; k++) {
            int f = s->faces.a[k], j;
            for (j = 0; j < m->fn[f]; j++) {
                double *uv = m->cuv + 2 * (m->fc[f] + j);
                uv[0] = r[0] + (s->x + (uv[0] - s->lo[0]) * lo) / tw;
                uv[1] = r[1] + (s->y + (uv[1] - s->lo[1]) * lo) / th;
            }
        }
    }
}

static island *collect_islands(pl_ctx *c, const ivec *fs, const int *id, int n) {
    island *isl = PL_NEW(&c->scratch, island, n + 1);
    int i;
    for (i = 0; i < n; i++) isl[i].index = i;
    for (i = 0; i < fs->n; i++) iv_push(&c->scratch, &isl[id[fs->a[i]]].faces, fs->a[i]);
    return isl;
}

void op_uv_pack(pl_ctx *c, const value *a, const uint8_t *g) {
    ivec fs = uv_faces(c, "uv.pack");
    double r[4], tw, th;
    int *id, n;
    island *isl;
    target_region(c, &fs, r, &tw, &th, 0);
    n = uv_islands(c, &fs, &id);
    isl = collect_islands(c, &fs, id, n);
    pack_islands(c, isl, n, r, tw, th, opt_num(c, "margin", 2), opt_bool(c, "turn", 1), 1);
}

/* Unwrap: charts grown from the lowest unassigned face across edges (not seams) to faces whose
 * normal is within `angle` of the chart's first face; each chart projected planar along its
 * summed normal; then packed into the region. */
void op_uv_unwrap(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.unwrap");
    double r[4], tw, th, lim = dm_cosd(opt_num(c, "angle", 45));
    int *chart = PL_NEW(&c->scratch, int, m->nf + 1), *queue = PL_NEW(&c->scratch, int, m->nf + 1);
    uint8_t *in = PL_NEW(&c->scratch, uint8_t, m->nf + 1);
    v3 *fn = PL_NEW(&c->scratch, v3, m->nf + 1);
    int i, k, n = 0;
    island *isl;
    target_region(c, &fs, r, &tw, &th, 0);
    mesh_adj(m);
    for (i = 0; i < m->nf; i++) chart[i] = -1;
    for (i = 0; i < fs.n; i++) {
        in[fs.a[i]] = 1;
        fn[fs.a[i]] = mesh_face_normal(m, fs.a[i]);
    }
    for (i = 0; i < fs.n; i++) {
        int seed = fs.a[i], qh = 0, qt = 0;
        if (chart[seed] >= 0) continue;
        chart[seed] = n;
        queue[qt++] = seed;
        while (qh < qt) {
            int f = queue[qh++];
            for (k = 0; k < m->fn[f]; k++) {
                int e = m->cedge[m->fc[f] + k], j;
                if (mesh_edge_flags(m, m->ev[2 * e], m->ev[2 * e + 1]) & EA_SEAM) continue;
                for (j = m->ef_off[e]; j < m->ef_off[e + 1]; j++) {
                    int o = m->ef[j];
                    if (!in[o] || chart[o] >= 0) continue;
                    if (v3_dot(fn[o], fn[seed]) < lim) continue;
                    chart[o] = n;
                    queue[qt++] = o;
                }
            }
        }
        n++;
    }
    isl = collect_islands(c, &fs, chart, n);
    for (i = 0; i < n; i++) {
        v3 nn = region_normal(m, isl[i].faces.a, isl[i].faces.n), s, t;
        if (v3_len2(nn) == 0) nn = V3(0, 0, 1);
        planar_basis(nn, &s, &t);
        for (k = 0; k < isl[i].faces.n; k++) project_face(c, isl[i].faces.a[k], s, t, 1, 0, 0);
    }
    /* fresh projections: charts that happen to project alike are still separate charts */
    pack_islands(c, isl, n, r, tw, th, opt_num(c, "margin", 2), 1, 0);
    pl_set_group(c, "charts", K_FACE, fs.a, fs.n);
}

/* uv.corners: UVs for points, wherever the selected faces have a corner at one */
void op_uv_corners(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.corners");
    const value *at = opt(c, "at"), *px = opt(c, "pixels"), *uvv = opt(c, "uv"), *list = px ? px : uvv;
    double tol = opt_num(c, "tol", 0.001);
    int n = at->u.l->n, i, k, j, hits = 0;
    if (!px == !uvv) pl_fail(c, "arguments", "give the UVs as pixels: or as uv: (one of them)");
    if (list->u.l->n != n) pl_fail(c, "arguments", "uv.corners needs as many UVs (%d) as points (%d)", list->u.l->n, n);
    if (!(tol >= 0)) pl_fail(c, "arguments", "tol can't be negative");
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        double tw = 1, th = 1;
        if (px) {
            if (tx < 0 || !c->textures[tx].w)
                pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
            tw = c->textures[tx].w;
            th = c->textures[tx].h;
        }
        for (k = 0; k < m->fn[f]; k++) {
            v3 p = m->co[mesh_fv(m, f, k)];
            for (j = 0; j < n; j++) {
                v3 d = v3_sub(p, av_vec3(&at->u.l->items[j]));
                if (dm_abs(d.x) <= tol && dm_abs(d.y) <= tol && dm_abs(d.z) <= tol) break;
            }
            if (j == n) {
                if (m->fflags[f] & FF_HAS_UV) continue;
                pl_fail(c, "uv-missing", "uv.corners: a face without UVs has a corner at none of the points: [%g, %g, %g]", p.x, p.y, p.z);
            }
            hits++;
            m->cuv[2 * (m->fc[f] + k)] = list->u.l->items[j].u.l->items[0].u.n / tw;
            m->cuv[2 * (m->fc[f] + k) + 1] = list->u.l->items[j].u.l->items[1].u.n / th;
        }
        m->fflags[f] |= FF_HAS_UV;
    }
    if (!hits) pl_fail(c, "arguments", "uv.corners: no selected face has a corner at any of the points");
}

/* ------------------------------------------------------------------ sharing by symmetry */

/* Each selected face takes its UVs from its mirror image across the plane axis = at (a face on
 * the mirrored vertices), so both sides use the same region of the texture. Faces that are their
 * own mirror image keep their UVs. */
/* uv.flipbook name (spec/operations.md): a flipbook that lists each frame's outline (the polygon's
 * corners on the texture, as an old game's animation does). Each corner finds its UV in the first
 * outline and takes the same point of every later one, into layers name1, name2, ... or the ones
 * layers: names. */
void op_uv_flipbook(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.flipbook");
    const char *name = opt_str(c, "name", "");
    const value *px = opt(c, "pixels"), *uvv = opt(c, "uv"), *names = opt(c, "layers"), *list;
    int nfr, npt, i, k, j, *layer;
    if (!px == !uvv) pl_fail(c, "arguments", "give the outlines as pixels: or as uv: (one of them)");
    if (!opt(c, "name") == !names) pl_fail(c, "arguments", "give a name (layers name1, name2, ...) or layers: [names] (one of them)");
    if (opt(c, "name") && !*name) pl_fail(c, "arguments", "uv.flipbook needs a name for its layers");
    list = px ? px : uvv;
    nfr = list->u.l->n;
    npt = list->u.l->items[0].u.l->n;
    if (nfr < 2) pl_fail(c, "arguments", "uv.flipbook needs the first frame's outline and at least one more");
    for (k = 1; k < nfr; k++)
        if (list->u.l->items[k].u.l->n != npt)
            pl_fail(c, "arguments", "uv.flipbook: outline %d has %d points, the first %d", k, list->u.l->items[k].u.l->n, npt);
    if (names && names->u.l->n != nfr - 1)
        pl_fail(c, "arguments", "uv.flipbook: layers: names %d layers for %d outlines after the first", names->u.l->n, nfr - 1);
    layer = PL_NEW(&c->scratch, int, nfr);
    for (k = 1; k < nfr; k++) {
        char buf[96];
        if (names) {
            if (!*names->u.l->items[k - 1].u.s) pl_fail(c, "arguments", "uv.flipbook: layer %d has an empty name", k);
            snprintf(buf, sizeof buf, "%s", names->u.l->items[k - 1].u.s);
        } else
            snprintf(buf, sizeof buf, "%.80s%d", name, k);
        layer[k] = pl_uv_layer(c, buf, 1);
        if (layer[k] == (c->uvl_swapped ? c->uvl_swapped : 0))
            pl_fail(c, "arguments", "uv.flipbook would write layer '%s', the one it reads (switch with uv.layer)", buf);
        mesh_ensure_uvl(m, layer[k]);
    }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], tx = c->matdefs[m->fmat[f]].texture;
        double tw = 1, th = 1;
        if (px) {
            if (tx < 0 || !c->textures[tx].w)
                pl_fail(c, "arguments", "pixels: needs the faces' material to have a texture with a declared size");
            tw = c->textures[tx].w;
            th = c->textures[tx].h;
        }
        if (!(m->fflags[f] & FF_HAS_UV)) pl_fail(c, "arguments", "uv.flipbook: face %d has no UVs to find in the first outline", f);
        for (j = 0; j < m->fn[f]; j++) {
            int cn = m->fc[f] + j, hit = -1, p;
            double u = m->cuv[2 * cn], v = m->cuv[2 * cn + 1];
            for (p = 0; p < npt && hit < 0; p++) {
                const value *q = &list->u.l->items[0].u.l->items[p];
                if (dm_abs(q->u.l->items[0].u.n / tw - u) <= 1e-6 && dm_abs(q->u.l->items[1].u.n / th - v) <= 1e-6) hit = p;
            }
            if (hit < 0)
                pl_fail(c, "arguments", "uv.flipbook: face %d has a corner at UV (%g, %g), which isn't a point of the first outline", f,
                        u, v);
            for (k = 1; k < nfr; k++) {
                const value *q = &list->u.l->items[k].u.l->items[hit];
                m->luv[layer[k]][2 * cn] = q->u.l->items[0].u.n / tw;
                m->luv[layer[k]][2 * cn + 1] = q->u.l->items[1].u.n / th;
                m->fuvl[f] |= 1u << layer[k];
            }
        }
    }
}

/* uv.layer name (spec/operations.md): the layer UV operations write from now on, made if new. */
void op_uv_layer(pl_ctx *c, const value *a, const uint8_t *g) {
    const char *name = opt_str(c, "name", "");
    if (!*name) pl_fail(c, "arguments", "a UV layer needs a name ('default' is the first one)");
    c->uvl_active = pl_uv_layer(c, name, 1);
}

void op_uv_mirror(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "uv.mirror");
    int axis = opt(c, "axis") ? av_axis(opt(c, "axis")) : 0, i, k, missing = 0;
    double at = opt_num(c, "at", c->sym_axis == axis ? c->sym_at : 0); /* the mirror editing plane's, on its axis */
    int *mir = PL_NEW(&c->scratch, int, m->nv + 1);
    ivec bad;
    memset(&bad, 0, sizeof bad);
    mesh_adj(m);
    pl_mirror_twins(c, axis, at, mir);
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f], cand, self = 1;
        for (k = 0; k < n; k++) {
            if (mir[mesh_fv(m, f, k)] < 0) break;
            if (mir[mesh_fv(m, f, k)] != mesh_fv(m, f, k)) self = 0;
        }
        if (k < n) {
            iv_push(&c->scratch, &bad, f);
            missing++;
            continue;
        }
        if (self) continue;
        cand = pl_mirror_face(m, mir, f);
        if (cand < 0 || cand == f) {
            iv_push(&c->scratch, &bad, f);
            missing++;
            continue;
        }
        if (!(m->fflags[cand] & FF_HAS_UV)) {
            plob_diag *d = pl_diag(c, PLOB_ERROR, "uv-missing", "uv.mirror: the mirror image of a selected face has no UVs to copy");
            pl_diag_elems(c, d, K_FACE, &cand, 1);
            longjmp(c->jb, 1);
        }
        for (k = 0; k < n; k++) {
            int ck = mesh_face_corner(m, cand, mir[mesh_fv(m, f, k)]);
            m->cuv[2 * (m->fc[f] + k)] = m->cuv[2 * (m->fc[cand] + ck)];
            m->cuv[2 * (m->fc[f] + k) + 1] = m->cuv[2 * (m->fc[cand] + ck) + 1];
        }
        m->fflags[f] |= FF_HAS_UV;
    }
    if (missing) {
        plob_diag *d = pl_diag(c, PLOB_ERROR, "topology", "uv.mirror: %d selected face%s no mirror image across %c = %g", missing,
                               missing == 1 ? " has" : "s have", "xyz"[axis], at);
        pl_diag_elems(c, d, K_FACE, bad.a, bad.n);
        longjmp(c->jb, 1);
    }
}

/* ------------------------------------------------------------------ bake */

/* Record a bake of object `from` onto the selected faces of the current object, into a declared
 * texture without a file. The pixels are computed later by plob_bake. */
/* Source faces in a textured material whose texture the bake won't apply: faces without UVs, and
 * textures without a file (bake targets, never read). They bake in the material's plain color,
 * white unless given; usually the source is a copy of the target that kept its materials. */
static void warn_plain_source(pl_ctx *c, const pl_bake *b, const char *from) {
    const mesh *h = &b->high;
    int f, n, nouv = 0, nbaked = 0, first = -1;
    char parts[160];
    plob_diag *d;
    v3 at;
    if (strcmp(b->map, "lit") && strcmp(b->map, "albedo")) return;
    for (f = 0; f < h->nf; f++) {
        int t = c->matdefs[h->fmat[f]].texture;
        if (t < 0) continue;
        if (!(h->fflags[f] & FF_HAS_UV)) nouv++;
        else if (!c->textures[t].file) nbaked++;
        else continue;
        if (first < 0) first = f;
    }
    if (first < 0) return;
    n = nouv + nbaked;
    if (nouv && nbaked)
        snprintf(parts, sizeof parts, "%d have no UVs, and %d use a texture without a file (bakes read only files)", nouv, nbaked);
    else if (nouv) snprintf(parts, sizeof parts, "%s no UVs", n == 1 ? "it has" : "they have");
    else snprintf(parts, sizeof parts, "%s a texture without a file (bakes read only files)", n == 1 ? "it uses" : "they use");
    at = mesh_face_center(h, first);
    d = pl_diag(c, PLOB_WARNING, "bake-untextured",
                "%d face%s of '%s' bake%s in %s material's plain color although the material has a texture: %s (%smaterial "
                "'%s'). Give %s %sa material without a texture",
                n, n == 1 ? "" : "s", from, n == 1 ? "s" : "", n == 1 ? "its" : "their", parts, n == 1 ? "" : "e.g. ",
                c->mats[h->fmat[first]], n == 1 ? "it" : "them", nbaked ? "" : "UVs, or ");
    d->has_at = 1; /* no element list: the faces belong to the source object, not the current one */
    d->at[0] = at.x;
    d->at[1] = at.y;
    d->at[2] = at.z;
}

void op_bake(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = uv_faces(c, "bake");
    const char *tex = opt_str(c, "texture", ""), *from = opt_str(c, "from", "");
    int t = pl_texture_find(c, tex), src = -1, i;
    pl_bake *b;
    if (t < 0) pl_fail(c, "unknown-texture", "no texture '%s' has been declared", tex);
    if (c->textures[t].file) pl_fail(c, "arguments", "texture '%s' comes from a file; a bake needs a texture declared without file:", tex);
    if (!c->textures[t].w) pl_fail(c, "arguments", "texture '%s' needs a size to bake into", tex);
    if (c->textures[t].baked) pl_fail(c, "redefined", "texture '%s' is already baked by an earlier step", tex);
    for (i = 0; i < c->nobjs; i++)
        if (!strcmp(c->objs[i].name, from)) src = i;
    if (src < 0) pl_fail(c, "unknown-object", "there is no object '%s' to bake from", from);
    if (!pl_object_mesh(c, src)->nf) pl_fail(c, "topology", "object '%s' has no faces to bake", from);
    PL_ARENA_RESERVE(&c->keep, pl_bake, c->bakes, c->capbakes, c->nbakes + 1);
    b = &c->bakes[c->nbakes];
    memset(b, 0, sizeof *b);
    b->texture = t;
    b->map = opt_str(c, "map", "lit");
    b->source_obj = src;
    b->target_obj = c->curobj;
    b->step = c->step;
    mesh_init(&b->low);
    mesh_init(&b->high);
    mesh_copy(&b->low, m);
    mesh_copy(&b->high, pl_object_mesh(c, src));
    b->nowners = fs.n;
    b->owners = PL_NEW(&c->keep, int, fs.n + 1);
    memcpy(b->owners, fs.a, sizeof(int) * (size_t)fs.n);
    b->sun = v3_norm(opt_vec3(c, "sun", V3(-0.4, -0.5, 0.77)));
    if (v3_len2(b->sun) == 0) pl_fail(c, "arguments", "sun: is a direction toward the sun and can't be zero");
    b->sun_color = opt_vec3(c, "sunColor", V3(1, 0.96, 0.9));
    b->sky_color = opt_vec3(c, "sky", V3(0.55, 0.62, 0.72));
    b->ground_color = opt_vec3(c, "ground", V3(0.35, 0.33, 0.3));
    b->sun_angle = opt_num(c, "sunAngle", 2);
    b->ao_distance = opt_num(c, "aoDistance", 0.5);
    b->samples = opt_int(c, "samples", 64);
    b->supersample = opt_int(c, "supersample", 2);
    b->cage = opt_num(c, "cage", 0.1);
    b->reach = opt_num(c, "reach", 0.1);
    b->padding = opt_int(c, "padding", 4);
    b->seed = (uint64_t)(int64_t)opt_int(c, "seed", 0) ^ c->seed;
    b->floor = opt_bool(c, "floor", 1);
    {
        const value *rv = opt(c, "range"); /* map 'height': by default the span the rays search */
        b->range[0] = rv ? rv->u.l->items[0].u.n : -b->reach;
        b->range[1] = rv ? rv->u.l->items[1].u.n : b->cage;
        if (!(b->range[1] > b->range[0])) pl_fail(c, "arguments", "range: is [lo, hi] in meters with hi > lo");
    }
    if (b->samples < 1 || b->samples > 4096) pl_fail(c, "arguments", "samples must be 1..4096");
    if (b->supersample < 1 || b->supersample > 8) pl_fail(c, "arguments", "supersample must be 1..8");
    if (b->cage < 0 || b->reach < 0 || b->ao_distance <= 0 || b->sun_angle < 0) pl_fail(c, "arguments", "cage, reach, sunAngle can't be negative; aoDistance must be positive");
    if (b->sun_angle >= 180) pl_fail(c, "arguments", "sunAngle is the sun's angular diameter and must be below 180 degrees");
    if (b->padding < 0 || b->padding > 64) pl_fail(c, "arguments", "padding must be 0..64");
    c->textures[t].baked = 1;
    c->nbakes++;
    warn_plain_source(c, b, from);
}
