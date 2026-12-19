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
