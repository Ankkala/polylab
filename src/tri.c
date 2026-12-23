/* Face triangulation and shading normals (spec/output.md). */
#include "internal.h"
#include "topo.h"

/* 2D projection of a face: drop the axis where the face's Newell normal is largest, keeping the
 * winding counter-clockwise. Ties prefer z, then y. */
static void project2d(const mesh *m, int f, double *xy) {
    v3 nn = mesh_face_newell(m, f);
    double ax = dm_abs(nn.x), ay = dm_abs(nn.y), az = dm_abs(nn.z);
    int drop = 2, k, n = m->fn[f];
    double sign;
    if (ax > ay && ax > az) drop = 0;
    else if (ay > az) drop = 1;
    sign = v3_comp(nn, drop) < 0 ? -1 : 1;
    for (k = 0; k < n; k++) {
        v3 p = m->co[mesh_fv(m, f, k)];
        if (drop == 0) {
            xy[2 * k] = p.y;
            xy[2 * k + 1] = p.z * sign;
        } else if (drop == 1) {
            xy[2 * k] = p.z;
            xy[2 * k + 1] = p.x * sign;
        } else {
            xy[2 * k] = p.x;
            xy[2 * k + 1] = p.y * sign;
        }
    }
}

static double cross2(const double *a, const double *b, const double *c) {
    return (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
}

/* p inside or on triangle abc (counter-clockwise) */
static int in_tri(const double *p, const double *a, const double *b, const double *c) {
    return cross2(a, b, p) >= 0 && cross2(b, c, p) >= 0 && cross2(c, a, p) >= 0;
}

int triangulate_face(const mesh *m, int f, int *out, pl_arena *A) {
    int n = m->fn[f], nt = 0;
    if (n < 3) return 0;
    if (n == 3) {
        out[0] = 0;
        out[1] = 1;
        out[2] = 2;
        return 1;
    }
    if (m->fflags[f] & FF_FAN) { /* from its first corner, whatever its shape */
        for (nt = 0; nt < n - 2; nt++) {
            out[3 * nt] = 0;
            out[3 * nt + 1] = nt + 1;
            out[3 * nt + 2] = nt + 2;
        }
        return nt;
    }
    if (n == 4) {
        double xy[8];
        int split02;
        project2d(m, f, xy);
        {
            double c0 = cross2(xy + 6, xy + 0, xy + 2), c1 = cross2(xy + 0, xy + 2, xy + 4);
            double c2 = cross2(xy + 2, xy + 4, xy + 6), c3 = cross2(xy + 4, xy + 6, xy + 0);
            if (c0 <= 0 || c2 <= 0) split02 = 1;      /* reflex or flat corner on the 0-2 diagonal */
            else if (c1 <= 0 || c3 <= 0) split02 = 0;
            else {
                v3 p0 = m->co[mesh_fv(m, f, 0)], p1 = m->co[mesh_fv(m, f, 1)];
                v3 p2 = m->co[mesh_fv(m, f, 2)], p3 = m->co[mesh_fv(m, f, 3)];
                split02 = v3_len2(v3_sub(p2, p0)) <= v3_len2(v3_sub(p3, p1));
            }
        }
        if (split02) {
            out[0] = 0; out[1] = 1; out[2] = 2;
            out[3] = 0; out[4] = 2; out[5] = 3;
        } else {
            out[0] = 0; out[1] = 1; out[2] = 3;
            out[3] = 1; out[4] = 2; out[5] = 3;
        }
        return 2;
    }
    {
        pl_mark mk = pl_arena_mark(A);
        double *xy = PL_NEW(A, double, 2 * n);
        int *idx = PL_NEW(A, int, n);
        int rem = n, i = 0, k, guard = 0;
        project2d(m, f, xy);
        for (k = 0; k < n; k++) idx[k] = k;
        while (rem > 3) {
            int found = -1, t;
            for (t = 0; t < rem; t++) {
                int ip = (i + t + rem - 1) % rem, ic = (i + t) % rem, in = (i + t + 1) % rem, j, ok;
                const double *a = xy + 2 * idx[ip], *b = xy + 2 * idx[ic], *c = xy + 2 * idx[in];
                if (cross2(a, b, c) <= 0) continue;
                ok = 1;
                for (j = 0; j < rem && ok; j++) {
                    const double *p = xy + 2 * idx[j];
                    if (j == ip || j == ic || j == in) continue;
                    if ((p[0] == a[0] && p[1] == a[1]) || (p[0] == b[0] && p[1] == b[1]) || (p[0] == c[0] && p[1] == c[1])) continue;
                    if (in_tri(p, a, b, c)) ok = 0;
                }
                if (ok) {
                    found = ic;
                    break;
                }
            }
            if (found < 0) found = i % rem; /* degenerate polygon: clip anyway */
            {
                int ip = (found + rem - 1) % rem, in = (found + 1) % rem;
                out[3 * nt] = idx[ip];
                out[3 * nt + 1] = idx[found];
                out[3 * nt + 2] = idx[in];
                nt++;
                for (k = found; k < rem - 1; k++) idx[k] = idx[k + 1];
                rem--;
                i = found % rem;
            }
            if (++guard > 4 * n) break;
        }
        out[3 * nt] = idx[0];
        out[3 * nt + 1] = idx[1];
        out[3 * nt + 2] = idx[2];
        nt++;
        pl_arena_reset(A, mk);
    }
    return nt;
}

/* Angle at corner k of face f, in degrees. */
static double corner_angle(const mesh *m, int f, int k) {
    int n = m->fn[f];
    v3 p = m->co[mesh_fv(m, f, k)];
    v3 a = v3_norm(v3_sub(m->co[mesh_fv(m, f, (k + n - 1) % n)], p));
    v3 b = v3_norm(v3_sub(m->co[mesh_fv(m, f, (k + 1) % n)], p));
    double d = v3_dot(a, b);
    if (d > 1) d = 1;
    if (d < -1) d = -1;
    return dm_acosd(d);
}

/* Can shading flow across the edge a-b? Both faces smooth, the edge manifold and not sharp. */
static int smooth_edge(mesh *m, int a, int b) {
    int e = mesh_edge(m, a, b), f0, f1;
    if (e < 0 || mesh_edge_nfaces(m, e) != 2) return 0;
    f0 = m->ef[m->ef_off[e]];
    f1 = m->ef[m->ef_off[e] + 1];
    if (!(m->fflags[f0] & FF_SMOOTH) || !(m->fflags[f1] & FF_SMOOTH)) return 0;
    return !(mesh_edge_flags(m, a, b) & EA_SHARP);
}

void corner_normals(const mesh *cm, pl_arena *A, v3 *out) {
    mesh *m = (mesh *)cm; /* adjacency is a cache */
    pl_mark mk = pl_arena_mark(A);
    v3 *fnrm = PL_NEW(A, v3, m->nf + 1);
    int *fan = PL_NEW(A, int, m->nf + 1);
    uint8_t *infan = PL_NEW(A, uint8_t, m->nf + 1);
    int f, k;
    mesh_adj(m);
    for (f = 0; f < m->nf; f++) fnrm[f] = mesh_face_normal(m, f);
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f];
        for (k = 0; k < n; k++) {
            int ci = m->fc[f] + k, v = m->cv[ci], nfan = 1, h, i;
            double x = 0, y = 0, z = 0;
            if (!(m->fflags[f] & FF_SMOOTH)) {
                out[ci] = fnrm[f];
                continue;
            }
            /* the smooth fan around v containing f */
            fan[0] = f;
            infan[f] = 1;
            for (h = 0; h < nfan; h++) {
                int g = fan[h], gk = mesh_face_corner(m, g, v), gn = m->fn[g], s;
                int nb[2];
                nb[0] = mesh_fv(m, g, (gk + gn - 1) % gn);
                nb[1] = mesh_fv(m, g, (gk + 1) % gn);
                for (s = 0; s < 2; s++) {
                    int e;
                    if (!smooth_edge(m, v, nb[s])) continue;
                    e = mesh_edge(m, v, nb[s]);
                    for (i = m->ef_off[e]; i < m->ef_off[e + 1]; i++) {
                        int o = m->ef[i];
                        if (!infan[o]) {
                            infan[o] = 1;
                            fan[nfan++] = o;
                        }
                    }
                }
            }
            pl_sort_ints_asc(A, fan, nfan);
            for (h = 0; h < nfan; h++) {
                int g = fan[h];
                double w = (m->fflags[f] & FF_WEIGHTED) ? mesh_face_area(m, g) : corner_angle(m, g, mesh_face_corner(m, g, v));
                x += fnrm[g].x * w;
                y += fnrm[g].y * w;
                z += fnrm[g].z * w;
                infan[g] = 0;
            }
            out[ci] = v3_norm(V3(x, y, z));
            if (v3_len2(out[ci]) == 0) out[ci] = fnrm[f];
        }
    }
    pl_arena_reset(A, mk);
}

/* A face's UV handedness (spec/output.md): the sign of its UV polygon's signed area, 0 without UVs
 * or with zero area. Mirrored faces have the other sign. */
static int uv_handedness(const mesh *m, int f) {
    double a = 0;
    int k, n = m->fn[f];
    if (!(m->fflags[f] & FF_HAS_UV)) return 0;
    for (k = 0; k < n; k++) {
        const double *p = &m->cuv[2 * (m->fc[f] + k)], *q = &m->cuv[2 * (m->fc[f] + (k + 1) % n)];
        a += p[0] * q[1] - q[0] * p[1];
    }
    return a > 0 ? 1 : a < 0 ? -1 : 0;
}

static double tri_len3(double x, double y, double z) { return dm_sqrt(x * x + y * y + z * z); }

/* Per-vertex tangents (spec/output.md): each triangle with UVs adds its unit dP/du and unit -dP/dv,
 * times its area, to its three vertices, in triangle order; then the tangent is made perpendicular
 * to the normal, and w says which way the bitangent goes. */
static void vertex_tangents(const mesh *m, int nv, const double *pos, const double *nor, const double *uv, int ntris, const int *tri,
                            const int *tface, double *tan) {
    double *bs = (double *)pl_realloc(NULL, sizeof(double) * (size_t)(3 * nv + 3));
    int t, i, k;
    for (i = 0; i < 4 * nv; i++) tan[i] = 0;
    for (i = 0; i < 3 * nv; i++) bs[i] = 0;
    for (t = 0; t < ntris; t++) {
        const int *v = &tri[3 * t];
        double e1[3], e2[3], su[3], sv[3], du1, dv1, du2, dv2, r, lu, lv, area, cx, cy, cz;
        if (!(m->fflags[tface[t]] & FF_HAS_UV)) continue;
        for (k = 0; k < 3; k++) {
            e1[k] = pos[3 * v[1] + k] - pos[3 * v[0] + k];
            e2[k] = pos[3 * v[2] + k] - pos[3 * v[0] + k];
        }
        du1 = uv[2 * v[1]] - uv[2 * v[0]];
        dv1 = uv[2 * v[1] + 1] - uv[2 * v[0] + 1];
        du2 = uv[2 * v[2]] - uv[2 * v[0]];
        dv2 = uv[2 * v[2] + 1] - uv[2 * v[0] + 1];
        r = du1 * dv2 - du2 * dv1;
        if (r == 0) continue;
        for (k = 0; k < 3; k++) {
            su[k] = (e1[k] * dv2 - e2[k] * dv1) / r;
            sv[k] = (e2[k] * du1 - e1[k] * du2) / r;
        }
        lu = tri_len3(su[0], su[1], su[2]);
        lv = tri_len3(sv[0], sv[1], sv[2]);
        cx = e1[1] * e2[2] - e1[2] * e2[1];
        cy = e1[2] * e2[0] - e1[0] * e2[2];
        cz = e1[0] * e2[1] - e1[1] * e2[0];
        area = tri_len3(cx, cy, cz) / 2;
        if (!(lu > 0) || !(lv > 0)) continue;
        for (i = 0; i < 3; i++)
            for (k = 0; k < 3; k++) {
                tan[4 * v[i] + k] += su[k] / lu * area;
                bs[3 * v[i] + k] += -sv[k] / lv * area;
            }
    }
    for (i = 0; i < nv; i++) {
        const double *n = &nor[3 * i];
        double *tv = &tan[4 * i], d = n[0] * tv[0] + n[1] * tv[1] + n[2] * tv[2], l, c[3];
        for (k = 0; k < 3; k++) tv[k] = tv[k] - n[k] * d;
        l = tri_len3(tv[0], tv[1], tv[2]);
        if (!(l > 1e-12)) { /* no UVs, or none that give a direction: any tangent perpendicular to n */
            double a[3] = {1, 0, 0};
            if (n[0] > 0.9 || n[0] < -0.9) a[0] = 0, a[1] = 1;
            d = n[0] * a[0] + n[1] * a[1] + n[2] * a[2];
            for (k = 0; k < 3; k++) tv[k] = a[k] - n[k] * d;
            l = tri_len3(tv[0], tv[1], tv[2]);
            for (k = 0; k < 3; k++) tv[k] = tv[k] / l;
            tv[3] = 1;
            continue;
        }
        for (k = 0; k < 3; k++) tv[k] = tv[k] / l;
        c[0] = n[1] * tv[2] - n[2] * tv[1];
        c[1] = n[2] * tv[0] - n[0] * tv[2];
        c[2] = n[0] * tv[1] - n[1] * tv[0];
        tv[3] = c[0] * bs[3 * i] + c[1] * bs[3 * i + 1] + c[2] * bs[3 * i + 2] < 0 ? -1 : 1;
    }
    pl_free(bs);
}

/* Render-ready triangles (spec/output.md): output vertices, triangles and tangents, allocated in A;
 * cmap (m->nc entries) gets each corner's output vertex. */
void pl_render_tris(const mesh *m, pl_arena *A, plob_tris *o, int *cmap) {
    v3 *cn = PL_NEW(A, v3, m->nc + 1);
    int ntris = 0, f, k, nv = 0;
    int *tri, *tface;
    double *pos, *nor, *uv, *col, **luv;
    int any_col = 0, nl = m->nuvl > 1 ? m->nuvl : 1, l;
    int *src;
    int *head = PL_NEW(A, int, m->nv + 1), *nextv = PL_NEW(A, int, m->nc + 1);
    signed char *hand = PL_NEW(A, signed char, m->nc + 1), *fhand = PL_NEW(A, signed char, m->nf + 1);
    double *tan;
    corner_normals(m, A, cn);
    for (f = 0; f < m->nf; f++) fhand[f] = (signed char)uv_handedness(m, f);
    /* unique (vertex, normal, uv) in corner order; candidates kept in a list per source vertex */
    for (f = 0; f < m->nv; f++) head[f] = -1;
    pos = PL_NEW(A, double, 3 * m->nc + 3);
    nor = PL_NEW(A, double, 3 * m->nc + 3);
    uv = PL_NEW(A, double, 2 * m->nc + 2);
    col = PL_NEW(A, double, 4 * m->nc + 4);
    luv = PL_NEW(A, double *, nl);
    luv[0] = uv;
    for (l = 1; l < nl; l++) luv[l] = PL_NEW(A, double, 2 * m->nc + 2);
    src = PL_NEW(A, int, m->nc + 1);
    for (f = 0; f < m->nf; f++) {
        for (k = 0; k < m->fn[f]; k++) {
            int ci = m->fc[f] + k, v = m->cv[ci], j, found = -1;
            double u0 = 0, u1 = 0, cc[4] = {1, 1, 1, 1};
            if (m->fflags[f] & FF_HAS_UV) {
                u0 = m->cuv[2 * ci];
                u1 = m->cuv[2 * ci + 1];
            }
            if (m->fflags[f] & FF_HAS_COLOR) {
                memcpy(cc, m->ccol + 4 * ci, sizeof cc);
                any_col = 1;
            }
            for (j = head[v]; j >= 0; j = nextv[j])
                if (nor[3 * j] == cn[ci].x && nor[3 * j + 1] == cn[ci].y && nor[3 * j + 2] == cn[ci].z &&
                    uv[2 * j] == u0 && uv[2 * j + 1] == u1 && hand[j] == fhand[f] && col[4 * j] == cc[0] && col[4 * j + 1] == cc[1] &&
                    col[4 * j + 2] == cc[2] && col[4 * j + 3] == cc[3]) {
                    int same = 1;
                    for (l = 1; l < nl && same; l++) {
                        int has = (m->fuvl[f] >> l) & 1;
                        same = luv[l][2 * j] == (has ? m->luv[l][2 * ci] : 0) && luv[l][2 * j + 1] == (has ? m->luv[l][2 * ci + 1] : 0);
                    }
                    if (!same) continue;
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
                memcpy(col + 4 * found, cc, sizeof cc);
                for (l = 1; l < nl; l++) {
                    int has = (m->fuvl[f] >> l) & 1;
                    luv[l][2 * found] = has ? m->luv[l][2 * ci] : 0;
                    luv[l][2 * found + 1] = has ? m->luv[l][2 * ci + 1] : 0;
                }
                hand[found] = fhand[f];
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
    o->nverts = nv;
    o->positions = pos;
    o->normals = nor;
    o->uvs = uv;
    o->colors = col;
    o->has_colors = any_col;
    o->nuv_layers = nl;
    o->layer_uvs = (const double *const *)luv;
    o->source_vert = src;
    o->ntris = ntris;
    o->indices = tri;
    o->tri_face = tface;
    tan = PL_NEW(A, double, 4 * nv + 4);
    vertex_tangents(m, nv, pos, nor, uv, ntris, tri, tface, tan);
    o->tangents = tan;
}
