/* Primitives (spec/operations.md, "Primitives"). Each lists its vertices and faces in a defined
 * order, builds around the origin along +Z, maps Z onto `axis`, rotates, moves to `at`, tags, and
 * selects its faces. */
#include "ops.h"

/* x = size * ((2i - n) / 2n): the fraction is one rounding of a ratio of small integers, so the
 * ends are exactly -size/2 and size/2, the middle exactly 0, and the lattice is symmetric. */
static double lattice(double size, int i, int n) { return size * ((double)(2 * i - n) / (2 * n)); }

/* Cyclic permutation taking local Z onto the requested axis (exact, keeps handedness). */
static v3 to_axis(v3 p, int axis) {
    if (axis == 0) return V3(p.z, p.x, p.y);
    if (axis == 1) return V3(p.y, p.z, p.x);
    return p;
}

static int prim_axis(pl_ctx *c) {
    const value *v = opt(c, "axis");
    return v ? av_axis(v) : 2;
}

static int addv(pl_ctx *c, int axis, double x, double y, double z) {
    return mesh_add_vert(&c->m, to_axis(V3(x, y, z), axis));
}

static void face3(pl_ctx *c, int a, int b, int d) {
    int v[3];
    v[0] = a; v[1] = b; v[2] = d;
    mesh_add_face(&c->m, v, 3, -1);
}

static void face4(pl_ctx *c, int a, int b, int d, int e) {
    int v[4];
    v[0] = a; v[1] = b; v[2] = d; v[3] = e;
    mesh_add_face(&c->m, v, 4, -1);
}

static void finish(pl_ctx *c, int v0, int f0, int w0) {
    place_new(c, v0, f0, w0);
    if (c->m.nf > f0) select_new_faces(c, f0);
}

static int need_int(pl_ctx *c, const char *name, int dflt, int lo, int hi) {
    int v = opt_int(c, name, dflt);
    if (v < lo || v > hi) pl_fail(c, "arguments", "'%s' must be between %d and %d", name, lo, hi);
    return v;
}

static double need_pos(pl_ctx *c, const char *name, double dflt) {
    double v = opt_num(c, name, dflt);
    if (!(v > 0)) pl_fail(c, "arguments", "'%s' must be greater than 0", name);
    return v;
}

/* ------------------------------------------------------------------ plane, grid */

void op_add_plane(pl_ctx *c, const value *a, const uint8_t *g) {
    v3 s = opt_num_or_vec(c, "size", V3(1, 1, 1));
    int v0 = c->m.nv, f0 = c->m.nf;
    if (!(s.x > 0 && s.y > 0)) pl_fail(c, "arguments", "'size' must be greater than 0");
    addv(c, 2, -s.x / 2, -s.y / 2, 0);
    addv(c, 2, s.x / 2, -s.y / 2, 0);
    addv(c, 2, s.x / 2, s.y / 2, 0);
    addv(c, 2, -s.x / 2, s.y / 2, 0);
    face4(c, v0, v0 + 1, v0 + 2, v0 + 3);
    finish(c, v0, f0, c->m.nw);
}

/* One face through the points, in order, with vertices of its own. */
static void face_through(pl_ctx *c, const value *pts, const char *what) {
    int n = pts->u.l->n, i, *vs;
    if (n < 3 || n > 1000) pl_fail(c, "arguments", "%s takes 3 to 1000 corners%s", what, what[8] ? " a face" : "");
    vs = PL_NEW(&c->scratch, int, n);
    for (i = 0; i < n; i++) vs[i] = mesh_add_vert(&c->m, av_vec3(&pts->u.l->items[i]));
    mesh_add_face(&c->m, vs, n, -1);
}

void op_add_face(pl_ctx *c, const value *a, const uint8_t *g) {
    int v0 = c->m.nv, f0 = c->m.nf;
    face_through(c, opt(c, "corners"), "add.face");
    finish(c, v0, f0, c->m.nw);
}

/* The surface between outlines of as many points each, the quads between one and the next; an outline
 * of one point is a tip, triangles. */
static void cap(pl_ctx *c, const char *kind, int r0, int n, int top, int center);

/* the vertex a 'fan' cap goes round: the middle of the outline's n points from r0 on */
static int outline_middle(mesh *m, int r0, int n) {
    v3 p = V3(0, 0, 0);
    int i;
    for (i = 0; i < n; i++) p = v3_add(p, m->co[r0 + i]);
    return mesh_add_vert(m, V3(p.x / n, p.y / n, p.z / n));
}

void op_add_loft(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    const value *rings = opt(c, "outlines");
    int v0 = m->nv, f0 = m->nf, closed = opt_bool(c, "closed", 1), nr = rings->u.l->n, n = 1, i, k, at, mid[2];
    const char *all = opt_str(c, "cap", "none"), *ends[2];
    ends[0] = opt_str(c, "capStart", all);
    ends[1] = opt_str(c, "capEnd", all);
    if (nr < 2) pl_fail(c, "arguments", "add.loft takes at least two outlines");
    if (!closed && (strcmp(ends[0], "none") != 0 || strcmp(ends[1], "none") != 0))
        pl_fail(c, "arguments", "add.loft: a strip (closed: false) has no ends to cap");
    for (i = 0; i < nr; i++) {
        int p = rings->u.l->items[i].u.l->n;
        if (p == 1) {
            if (i > 0 && rings->u.l->items[i - 1].u.l->n == 1) pl_fail(c, "arguments", "add.loft: two outlines of one point in a row");
            continue;
        }
        if (n > 1 && p != n) pl_fail(c, "arguments", "add.loft: outline %d has %d points, the ones before %d", i + 1, p, n);
        n = p;
    }
    if (n < (closed ? 3 : 2)) pl_fail(c, "arguments", "add.loft: an outline needs at least %d points", closed ? 3 : 2);
    for (i = 0; i < nr; i++)
        for (k = 0; k < rings->u.l->items[i].u.l->n; k++) mesh_add_vert(m, av_vec3(&rings->u.l->items[i].u.l->items[k]));
    if (rings->u.l->items[0].u.l->n == 1) ends[0] = "none"; /* a tip is closed */
    if (rings->u.l->items[nr - 1].u.l->n == 1) ends[1] = "none";
    at = m->nv - n;
    for (i = 0; i < 2; i++) mid[i] = strcmp(ends[i], "fan") != 0 ? -1 : outline_middle(m, i ? at : v0, n);
    for (i = 0, at = v0; i + 1 < nr; i++) {
        int p = rings->u.l->items[i].u.l->n, q = rings->u.l->items[i + 1].u.l->n, next = at + p;
        for (k = 0; k < (closed ? n : n - 1); k++) {
            int k1 = (k + 1) % n, f[4];
            if (p == 1) { /* from a tip */
                f[0] = at;
                f[1] = next + k1;
                f[2] = next + k;
                mesh_add_face(m, f, 3, -1);
            } else {
                f[0] = at + k;
                f[1] = at + k1;
                f[2] = q == 1 ? next : next + k1;
                f[3] = next + k;
                mesh_add_face(m, f, q == 1 ? 3 : 4, -1);
            }
        }
        at = next;
    }
    cap(c, ends[0], v0, n, 0, mid[0]);
    cap(c, ends[1], at, n, 1, mid[1]);
    finish(c, v0, f0, m->nw);
}

void op_add_faces(pl_ctx *c, const value *a, const uint8_t *g) {
    const value *faces = opt(c, "faces");
    int v0 = c->m.nv, f0 = c->m.nf, i;
    for (i = 0; i < faces->u.l->n; i++) face_through(c, &faces->u.l->items[i], "add.faces");
    finish(c, v0, f0, c->m.nw);
}

void op_add_grid(pl_ctx *c, const value *a, const uint8_t *g) {
    v3 s = opt_num_or_vec(c, "size", V3(1, 1, 1));
    const value *dv = opt(c, "divisions");
    int nx = 4, ny = 4, i, j, v0 = c->m.nv, f0 = c->m.nf;
    if (dv) {
        if (dv->k == V_NUM) nx = ny = (int)dv->u.n;
        else {
            nx = (int)dv->u.l->items[0].u.n;
            ny = (int)dv->u.l->items[1].u.n;
        }
    }
    if (nx > 1000 || ny > 1000) pl_fail(c, "arguments", "at most 1000 divisions");
    if (!(s.x > 0 && s.y > 0)) pl_fail(c, "arguments", "'size' must be greater than 0");
    for (j = 0; j <= ny; j++)
        for (i = 0; i <= nx; i++) addv(c, 2, lattice(s.x, i, nx), lattice(s.y, j, ny), 0);
    for (j = 0; j < ny; j++)
        for (i = 0; i < nx; i++) {
            int p = v0 + j * (nx + 1) + i;
            face4(c, p, p + 1, p + nx + 2, p + nx + 1);
        }
    finish(c, v0, f0, c->m.nw);
}

/* ------------------------------------------------------------------ cube */

void op_add_cube(pl_ctx *c, const value *a, const uint8_t *g) {
    v3 s = opt_num_or_vec(c, "size", V3(1, 1, 1));
    const value *dv = opt(c, "divisions");
    int n[3] = {1, 1, 1}, i, j, k, ax, side;
    int v0 = c->m.nv, f0 = c->m.nf;
    int *id;
    double sz[3];
    sz[0] = s.x;
    sz[1] = s.y;
    sz[2] = s.z;
    if (!(s.x > 0 && s.y > 0 && s.z > 0)) pl_fail(c, "arguments", "'size' must be greater than 0");
    if (dv) {
        if (dv->k == V_NUM) n[0] = n[1] = n[2] = (int)dv->u.n;
        else
            for (i = 0; i < 3; i++) n[i] = (int)dv->u.l->items[i].u.n;
    }
    for (i = 0; i < 3; i++)
        if (n[i] > 500) pl_fail(c, "arguments", "at most 500 divisions");
    /* surface lattice points in (z, y, x) order, skipping the interior */
    id = PL_NEW(&c->scratch, int, (n[0] + 1) * (n[1] + 1) * (n[2] + 1));
    for (k = 0; k <= n[2]; k++)
        for (j = 0; j <= n[1]; j++)
            for (i = 0; i <= n[0]; i++) {
                int at = (k * (n[1] + 1) + j) * (n[0] + 1) + i;
                if (i > 0 && i < n[0] && j > 0 && j < n[1] && k > 0 && k < n[2]) {
                    id[at] = -1;
                    continue;
                }
                id[at] = mesh_add_vert(&c->m, V3(lattice(sz[0], i, n[0]), lattice(sz[1], j, n[1]), lattice(sz[2], k, n[2])));
            }
    /* sides in the order -x, +x, -y, +y, -z, +z; (u, v) axes with u x v = +axis */
    for (ax = 0; ax < 3; ax++)
        for (side = 0; side < 2; side++) {
            int u = (ax + 1) % 3, v = (ax + 2) % 3, iu, iv;
            for (iv = 0; iv < n[v]; iv++)
                for (iu = 0; iu < n[u]; iu++) {
                    int q[4][3], t, vid[4];
                    int du[4] = {0, 1, 1, 0}, dvv[4] = {0, 0, 1, 1};
                    for (t = 0; t < 4; t++) {
                        int tt = side ? t : (4 - t) % 4; /* -side: reversed winding, same start */
                        q[t][ax] = side ? n[ax] : 0;
                        q[t][u] = iu + du[tt];
                        q[t][v] = iv + dvv[tt];
                        vid[t] = id[(q[t][2] * (n[1] + 1) + q[t][1]) * (n[0] + 1) + q[t][0]];
                    }
                    face4(c, vid[0], vid[1], vid[2], vid[3]);
                }
        }
    finish(c, v0, f0, c->m.nw);
}

/* ------------------------------------------------------------------ round things */

static int segments(pl_ctx *c, int dflt) { return need_int(c, "segments", dflt, 3, 1024); }

/* Ring of n vertices at height z, angle spin + 360 * i / n from +X counter-clockwise about +Z. */
static int ring(pl_ctx *c, int axis, int n, double r, double z) {
    int first = c->m.nv, i, nops;
    double spin = op_param_index(&ops_table(&nops)[c->cur->op], "spin") >= 0 ? opt_num(c, "spin", 0) : 0;
    for (i = 0; i < n; i++) {
        double s, co;
        dm_sincosd(spin + 360.0 * i / n, &s, &co);
        addv(c, axis, r * co, r * s, z);
    }
    return first;
}

/* Fill the ring r0..r0+n-1 (counter-clockwise about +axis) as a cap facing +axis (top) or
 * -axis. ngon: one face; fan: triangles to `center`; quads: a strip of quads across the ring
 * (even n); grid: a Coons-patch grid of quads (n divisible by 4); none: open. */
static void cap(pl_ctx *c, const char *kind, int r0, int n, int top, int center) {
    int i, *order;
    if (!strcmp(kind, "none")) return;
    order = PL_NEW(&c->scratch, int, n);
    /* the bottom runs the other way, keeping the first vertex first */
    for (i = 0; i < n; i++) order[i] = top ? r0 + i : r0 + (n - i) % n;
    if (!strcmp(kind, "ngon")) {
        mesh_add_face(&c->m, order, n, -1);
        return;
    }
    if (!strcmp(kind, "fan")) {
        for (i = 0; i < n; i++) face3(c, center, order[i], order[(i + 1) % n]);
        return;
    }
    if (!strcmp(kind, "quads")) {
        if (n % 2) pl_fail(c, "arguments", "a 'quads' cap needs an even segment count (got %d)", n);
        /* pair vertices the same way on both caps, then fix the winding */
        for (i = 0; i + 1 < n / 2; i++) {
            int q0 = r0 + i, q1 = r0 + i + 1, q2 = r0 + n - 2 - i, q3 = r0 + (n - 1 - i) % n;
            if (top) face4(c, q0, q1, q2, q3);
            else face4(c, q3, q2, q1, q0);
        }
        return;
    }
    {
        /* grid: the ring mapped onto the border of a k x k square, the inside by Coons patch */
        int k = n / 4, j, *G;
        if (n % 4) pl_fail(c, "arguments", "a 'grid' cap needs a segment count divisible by 4 (got %d)", n);
        G = PL_NEW(&c->scratch, int, (k + 1) * (k + 1));
#define GI(ii, jj) G[(ii) * (k + 1) + (jj)]
        for (i = 0; i <= k; i++) {
            GI(i, 0) = order[i];
            GI(i, k) = order[3 * k - i];
        }
        for (j = 0; j <= k; j++) {
            GI(k, j) = order[k + j];
            GI(0, j) = order[(4 * k - j) % n];
        }
        for (i = 1; i < k; i++)
            for (j = 1; j < k; j++) {
                double u = (double)i / k, v = (double)j / k;
                v3 *co = c->m.co;
                v3 p = v3_scale(co[GI(i, 0)], 1 - v);
                p = v3_add(p, v3_scale(co[GI(i, k)], v));
                p = v3_add(p, v3_scale(co[GI(0, j)], 1 - u));
                p = v3_add(p, v3_scale(co[GI(k, j)], u));
                p = v3_sub(p, v3_scale(co[GI(0, 0)], (1 - u) * (1 - v)));
                p = v3_sub(p, v3_scale(co[GI(k, 0)], u * (1 - v)));
                p = v3_sub(p, v3_scale(co[GI(0, k)], (1 - u) * v));
                p = v3_sub(p, v3_scale(co[GI(k, k)], u * v));
                GI(i, j) = mesh_add_vert(&c->m, p);
            }
        for (i = 0; i < k; i++)
            for (j = 0; j < k; j++) face4(c, GI(i, j), GI(i + 1, j), GI(i + 1, j + 1), GI(i, j + 1));
#undef GI
    }
}

void op_add_cylinder(pl_ctx *c, const value *a, const uint8_t *g) {
    int n = segments(c, 16), rings = need_int(c, "rings", 1, 1, 1000), axis = prim_axis(c), k, i;
    double r = need_pos(c, "radius", 0.5), d = need_pos(c, "depth", 1);
    const char *capall = opt_str(c, "cap", "ngon");
    const char *cb = opt_str(c, "capBottom", capall), *ct = opt_str(c, "capTop", capall);
    int v0 = c->m.nv, f0 = c->m.nf, cbot = -1, ctop = -1;
    for (k = 0; k <= rings; k++) ring(c, axis, n, r, lattice(d, k, rings));
    if (!strcmp(cb, "fan")) cbot = addv(c, axis, 0, 0, -d / 2);
    if (!strcmp(ct, "fan")) ctop = addv(c, axis, 0, 0, d / 2);
    for (k = 0; k < rings; k++)
        for (i = 0; i < n; i++) {
            int p = v0 + k * n;
            face4(c, p + i, p + (i + 1) % n, p + n + (i + 1) % n, p + n + i);
        }
    cap(c, cb, v0, n, 0, cbot);
    cap(c, ct, v0 + rings * n, n, 1, ctop);
    finish(c, v0, f0, c->m.nw);
}

void op_add_cone(pl_ctx *c, const value *a, const uint8_t *g) {
    int n = segments(c, 16), axis = prim_axis(c), i;
    double r = need_pos(c, "radius", 0.5), rt = opt_num(c, "radiusTop", 0), d = need_pos(c, "depth", 1);
    const char *cp = opt_str(c, "cap", "ngon");
    int v0 = c->m.nv, f0 = c->m.nf, cbot = -1;
    if (rt < 0) pl_fail(c, "arguments", "'radiusTop' can't be negative");
    ring(c, axis, n, r, -d / 2);
    if (rt > 0) {
        int ctop = -1;
        ring(c, axis, n, rt, d / 2);
        if (!strcmp(cp, "fan")) {
            cbot = addv(c, axis, 0, 0, -d / 2);
            ctop = addv(c, axis, 0, 0, d / 2);
        }
        for (i = 0; i < n; i++) face4(c, v0 + i, v0 + (i + 1) % n, v0 + n + (i + 1) % n, v0 + n + i);
        cap(c, cp, v0, n, 0, cbot);
        cap(c, cp, v0 + n, n, 1, ctop);
    } else {
        int apex = addv(c, axis, 0, 0, d / 2);
        if (!strcmp(cp, "fan")) cbot = addv(c, axis, 0, 0, -d / 2);
        for (i = 0; i < n; i++) face3(c, v0 + i, v0 + (i + 1) % n, apex);
        cap(c, cp, v0, n, 0, cbot);
    }
    finish(c, v0, f0, c->m.nw);
}

void op_add_circle(pl_ctx *c, const value *a, const uint8_t *g) {
    int n = segments(c, 16), axis = prim_axis(c), i;
    double r = need_pos(c, "radius", 0.5);
    const char *fill = opt_str(c, "fill", "none");
    int v0 = c->m.nv, f0 = c->m.nf, w0 = c->m.nw, ctr = -1;
    ring(c, axis, n, r, 0);
    if (!strcmp(fill, "fan")) ctr = addv(c, axis, 0, 0, 0);
    if (!strcmp(fill, "none")) {
        for (i = 0; i < n; i++) mesh_add_wire(&c->m, v0 + i, v0 + (i + 1) % n);
    } else {
        cap(c, fill, v0, n, 1, ctr);
    }
    place_new(c, v0, f0, w0);
    if (!strcmp(fill, "none")) {
        int *pairs = PL_NEW(&c->scratch, int, 2 * n);
        for (i = 0; i < n; i++) {
            pairs[2 * i] = v0 + i;
            pairs[2 * i + 1] = v0 + (i + 1) % n;
        }
        sel_edges(&c->m, &c->scratch, pairs, n);
    } else {
        select_new_faces(c, f0);
    }
}

void op_add_uvsphere(pl_ctx *c, const value *a, const uint8_t *g) {
    int n = segments(c, 16), rings = need_int(c, "rings", 8, 2, 1024), axis = prim_axis(c), k, i;
    double r = need_pos(c, "radius", 0.5);
    int v0 = c->m.nv, f0 = c->m.nf, bot, top, first;
    bot = addv(c, axis, 0, 0, -r);
    first = c->m.nv;
    for (k = 1; k < rings; k++) {
        double s, co;
        dm_sincosd(-90 + 180.0 * k / rings, &s, &co);
        ring(c, axis, n, r * co, r * s);
    }
    top = addv(c, axis, 0, 0, r);
    for (i = 0; i < n; i++) face3(c, bot, first + (i + 1) % n, first + i);
    for (k = 0; k < rings - 2; k++)
        for (i = 0; i < n; i++) {
            int p = first + k * n;
            face4(c, p + i, p + (i + 1) % n, p + n + (i + 1) % n, p + n + i);
        }
    {
        int last = first + (rings - 2) * n;
        for (i = 0; i < n; i++) face3(c, top, last + i, last + (i + 1) % n);
    }
    finish(c, v0, f0, c->m.nw);
}

void op_add_quadsphere(pl_ctx *c, const value *a, const uint8_t *g) {
    int d = need_int(c, "divisions", 4, 1, 256), i, j, k, ax, side;
    double r = need_pos(c, "radius", 0.5);
    int v0 = c->m.nv, f0 = c->m.nf, n = d;
    int *id = PL_NEW(&c->scratch, int, (n + 1) * (n + 1) * (n + 1));
    for (k = 0; k <= n; k++)
        for (j = 0; j <= n; j++)
            for (i = 0; i <= n; i++) {
                int at = (k * (n + 1) + j) * (n + 1) + i;
                v3 p;
                if (i > 0 && i < n && j > 0 && j < n && k > 0 && k < n) {
                    id[at] = -1;
                    continue;
                }
                p = v3_scale(v3_norm(V3(lattice(2, i, n), lattice(2, j, n), lattice(2, k, n))), r);
                id[at] = mesh_add_vert(&c->m, p);
            }
    for (ax = 0; ax < 3; ax++)
        for (side = 0; side < 2; side++) {
            int u = (ax + 1) % 3, v = (ax + 2) % 3, iu, iv;
            for (iv = 0; iv < n; iv++)
                for (iu = 0; iu < n; iu++) {
                    int q[3], t, vid[4];
                    int du[4] = {0, 1, 1, 0}, dvv[4] = {0, 0, 1, 1};
                    for (t = 0; t < 4; t++) {
                        int tt = side ? t : (4 - t) % 4;
                        q[ax] = side ? n : 0;
                        q[u] = iu + du[tt];
                        q[v] = iv + dvv[tt];
                        vid[t] = id[(q[2] * (n + 1) + q[1]) * (n + 1) + q[0]];
                    }
                    face4(c, vid[0], vid[1], vid[2], vid[3]);
                }
        }
    finish(c, v0, f0, c->m.nw);
}

void op_add_torus(pl_ctx *c, const value *a, const uint8_t *g) {
    double R = need_pos(c, "radius", 0.5), r = need_pos(c, "minorRadius", 0.125);
    int n = segments(c, 16), m = need_int(c, "minorSegments", 8, 3, 1024), axis = prim_axis(c), i, j;
    int v0 = c->m.nv, f0 = c->m.nf;
    if (r >= R) pl_fail(c, "arguments", "'minorRadius' must be smaller than 'radius'");
    for (i = 0; i < n; i++) {
        double st, ct;
        dm_sincosd(opt_num(c, "spin", 0) + 360.0 * i / n, &st, &ct);
        for (j = 0; j < m; j++) {
            double sp, cp, w;
            dm_sincosd(360.0 * j / m, &sp, &cp);
            w = R + r * cp;
            addv(c, axis, w * ct, w * st, r * sp);
        }
    }
    for (i = 0; i < n; i++)
        for (j = 0; j < m; j++) {
            int i1 = (i + 1) % n, j1 = (j + 1) % m;
            face4(c, v0 + i * m + j, v0 + i1 * m + j, v0 + i1 * m + j1, v0 + i * m + j1);
        }
    finish(c, v0, f0, c->m.nw);
}
