/* Topology helpers shared by operations, and the basic topology operations: extrude, inset,
 * delete, duplicate, flip, triangulate, poke, fill, merge, collapse, weld. */
#include "ops.h"
#include "topo.h"

#include <stdio.h>

/* ------------------------------------------------------------------ regions and chains */

/* Connected components of a face set (faces joined by a shared edge), numbered in order of their
 * lowest face. region_of is sized m->nf (-1 for faces outside the set). */
int mesh_find_regions(mesh *m, pl_arena *A, const int *faces, int n, int **region_of) {
    int *rid = PL_NEW(A, int, m->nf + 1), *stack = PL_NEW(A, int, n + 1), i, nr = 0;
    uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1);
    mesh_adj(m);
    for (i = 0; i < m->nf; i++) rid[i] = -1;
    for (i = 0; i < n; i++) in[faces[i]] = 1;
    for (i = 0; i < n; i++) {
        int f = faces[i], sp = 0;
        if (rid[f] >= 0) continue;
        rid[f] = nr;
        stack[sp++] = f;
        while (sp) {
            int g = stack[--sp], k, j;
            for (k = 0; k < m->fn[g]; k++) {
                int e = m->cedge[m->fc[g] + k];
                for (j = m->ef_off[e]; j < m->ef_off[e + 1]; j++) {
                    int o = m->ef[j];
                    if (in[o] && rid[o] < 0) {
                        rid[o] = nr;
                        stack[sp++] = o;
                    }
                }
            }
        }
        nr++;
    }
    *region_of = rid;
    return nr;
}

/* Directed boundary edges of a face set: (a, b, face) for every face edge whose other faces are
 * all outside the set, in face order and corner order. */
int region_boundary(mesh *m, pl_arena *A, const uint8_t *in, const int *faces, int n, bedge **out) {
    int i, k, j, cnt = 0, cap = 16;
    bedge *b = PL_NEW(A, bedge, cap);
    mesh_adj(m);
    for (i = 0; i < n; i++) {
        int f = faces[i], fn = m->fn[f];
        for (k = 0; k < fn; k++) {
            int e = m->cedge[m->fc[f] + k], inside = 0;
            for (j = m->ef_off[e]; j < m->ef_off[e + 1]; j++)
                if (m->ef[j] != f && in[m->ef[j]]) inside = 1;
            if (inside) continue;
            if (cnt == cap) {
                bedge *nb = PL_NEW(A, bedge, cap * 2);
                memcpy(nb, b, sizeof(bedge) * (size_t)cnt);
                b = nb;
                cap *= 2;
            }
            b[cnt].a = mesh_fv(m, f, k);
            b[cnt].b = mesh_fv(m, f, (k + 1) % fn);
            b[cnt].f = f;
            cnt++;
        }
    }
    *out = b;
    return cnt;
}

/* Chains from undirected vertex pairs. Open chains first, each starting at its lowest-index end
 * (ends in ascending order); then closed loops, each starting at its lowest vertex and heading
 * to that vertex's lower-index neighbour. Returns the count, or -1 when a vertex joins more
 * than two of the edges (a branch). */
int chains_from_edges(pl_arena *A, const int *pairs, int np, chain **out) {
    int i, nv = 0, nch = 0;
    imap idx;
    int *vid, *deg, *nb, *used, *verts;
    chain *ch;
    imap_init(A, &idx, 2 * np + 2);
    verts = PL_NEW(A, int, 2 * np + 2);
    for (i = 0; i < 2 * np; i++)
        if (imap_get(&idx, (uint64_t)(uint32_t)pairs[i], -1) < 0) {
            imap_put(A, &idx, (uint64_t)(uint32_t)pairs[i], nv);
            verts[nv++] = pairs[i];
        }
    vid = PL_NEW(A, int, 2 * np + 2);
    deg = PL_NEW(A, int, nv + 1);
    nb = PL_NEW(A, int, 2 * nv + 2);
    used = PL_NEW(A, int, np + 1);
    for (i = 0; i < 2 * nv; i++) nb[i] = -1;
    for (i = 0; i < 2 * np; i++) vid[i] = imap_get(&idx, (uint64_t)(uint32_t)pairs[i], -1);
    for (i = 0; i < np; i++) {
        int a = vid[2 * i], b = vid[2 * i + 1];
        if (deg[a] >= 2 || deg[b] >= 2) return -1;
        nb[2 * a + deg[a]++] = i;
        nb[2 * b + deg[b]++] = i;
    }
    ch = PL_NEW(A, chain, np + 1);
    /* order vertices by index for the start rules */
    {
        int *ord = PL_NEW(A, int, nv + 1), pass;
        int *byidx = PL_NEW(A, int, nv + 1);
        for (i = 0; i < nv; i++) ord[i] = verts[i];
        pl_sort_ints_asc(A, ord, nv);
        for (i = 0; i < nv; i++) byidx[i] = imap_get(&idx, (uint64_t)(uint32_t)ord[i], -1);
        for (pass = 0; pass < 2; pass++)
            for (i = 0; i < nv; i++) {
                int s = byidx[i], cur, e;
                chain *c;
                if (pass == 0 && deg[s] != 1) continue;
                if (pass == 1 && deg[s] != 2) continue;
                if ((deg[s] >= 1 && used[nb[2 * s]]) && (deg[s] < 2 || used[nb[2 * s + 1]])) continue;
                c = &ch[nch++];
                memset(c, 0, sizeof *c);
                c->closed = pass == 1;
                iv_push(A, &c->verts, verts[s]);
                cur = s;
                /* first edge: the only one, or (closed) toward the lower-index neighbour */
                e = nb[2 * cur];
                if (pass == 1) {
                    int e0 = nb[2 * cur], e1 = nb[2 * cur + 1];
                    int o0 = vid[2 * e0] == cur ? vid[2 * e0 + 1] : vid[2 * e0];
                    int o1 = vid[2 * e1] == cur ? vid[2 * e1 + 1] : vid[2 * e1];
                    e = verts[o0] <= verts[o1] ? e0 : e1;
                }
                while (e >= 0 && !used[e]) {
                    int o = vid[2 * e] == cur ? vid[2 * e + 1] : vid[2 * e];
                    used[e] = 1;
                    if (o == s) break; /* closed */
                    iv_push(A, &c->verts, verts[o]);
                    cur = o;
                    e = nb[2 * cur] == e ? nb[2 * cur + 1] : nb[2 * cur];
                    if (deg[cur] < 2) e = -1;
                }
            }
    }
    *out = ch;
    return nch;
}

/* ------------------------------------------------------------------ editing helpers */

/* Insert vertices (ordered from a to b, vertex t at the parameter ts[t] between them) into edge a-b
 * of every face using it, and into a loose edge a-b. The faces keep their UVs and colors, the new
 * corners between those at a and b. Edge flags of a-b carry over to every piece. */
void mesh_insert_edge_verts(mesh *m, pl_arena *A, int a, int b, const int *vs, const double *ts, int n) {
    int f, k, i, t;
    uint32_t fl = mesh_edge_flags(m, a, b);
    for (f = 0; f < m->nf; f++) {
        int fn = m->fn[f];
        for (k = 0; k < fn; k++) {
            int p = mesh_fv(m, f, k), q = mesh_fv(m, f, (k + 1) % fn);
            if ((p == a && q == b) || (p == b && q == a)) {
                pl_mark mk = pl_arena_mark(A);
                int *nv = PL_NEW(A, int, fn + n), *src = PL_NEW(A, int, fn + n), j = 0, l2 = (k + 1) % fn;
                cattrs s = mesh_save_cattrs(m, A, f);
                for (i = 0; i < fn; i++) {
                    src[j] = i;
                    nv[j++] = mesh_fv(m, f, i);
                    if (i != k) continue;
                    for (t = 0; t < n; t++) {
                        int u = p == a ? t : n - 1 - t;
                        src[j] = fn + u;
                        nv[j++] = vs[u];
                    }
                }
                if (s.has || s.layers) {
                    s = cattrs_grow(A, &s, fn + n);
                    for (t = 0; t < n; t++) cattrs_lerp(&s, fn + t, p == a ? k : l2, p == a ? l2 : k, ts[t]);
                }
                mesh_set_face_verts(m, f, nv, fn + n);
                if (s.has || s.layers) mesh_put_cattrs(m, f, &s, src);
                pl_arena_reset(A, mk);
                break;
            }
        }
    }
    for (i = 0; i < m->nw; i++)
        if ((m->wire[2 * i] == a && m->wire[2 * i + 1] == b) || (m->wire[2 * i] == b && m->wire[2 * i + 1] == a)) {
            int prev = a;
            /* replace in place by the first piece, append the rest */
            m->wire[2 * i] = a < vs[0] ? a : vs[0];
            m->wire[2 * i + 1] = a < vs[0] ? vs[0] : a;
            prev = vs[0];
            for (t = 1; t <= n; t++) {
                int nx = t < n ? vs[t] : b;
                mesh_add_wire(m, prev, nx);
                prev = nx;
            }
            break;
        }
    if (fl) {
        int prev = a;
        mesh_set_edge_flags(m, a, b, 0, fl);
        for (t = 0; t <= n; t++) {
            int nx = t < n ? vs[t] : b;
            mesh_set_edge_flags(m, prev, nx, fl, 0);
            prev = nx;
        }
    }
    mesh_touch(m);
}

/* Split face f between its corners ka and kb: f keeps corners ka..kb, the new face (appended, same
 * attributes) gets kb..ka, both with their corners' UVs and colors. Returns the new face. */
int mesh_split_face(mesh *m, pl_arena *A, int f, int ka, int kb) { return mesh_split_face_by(m, A, f, ka, kb, NULL, 0, NULL); }

void facepic_take(const mesh *m, pl_arena *A, int f, facepic *q) {
    int k, n = m->fn[f];
    q->co = PL_NEW(A, v3, n);
    q->tri = PL_NEW(A, int, 3 * n);
    for (k = 0; k < n; k++) q->co[k] = m->co[mesh_fv(m, f, k)];
    q->at = mesh_save_cattrs(m, A, f);
    q->nt = triangulate_face(m, f, q->tri, A);
}

/* UVs and colors at p: of the picture's triangle nearest it, whose plane goes on past its sides */
void facepic_mix(cattrs *s, int k, const facepic *q, v3 p) {
    v3 u, v, w, nn;
    const int *best = NULL;
    double bd = 0, l2;
    int t;
    for (t = 0; t < q->nt; t++) {
        const int *c = q->tri + 3 * t;
        double d = point_tri_dist2(p, q->co[c[0]], q->co[c[1]], q->co[c[2]]);
        if (best && d >= bd) continue;
        best = c;
        bd = d;
    }
    if (!best) return;
    u = q->co[best[0]];
    v = q->co[best[1]];
    w = q->co[best[2]];
    nn = v3_cross(v3_sub(v, u), v3_sub(w, u));
    l2 = v3_len2(nn);
    cattrs_mix(s, k, &q->at, best[0], best[1], best[2], v3_dot(v3_cross(v3_sub(u, w), v3_sub(p, w)), nn) / l2,
               v3_dot(v3_cross(v3_sub(v, u), v3_sub(p, u)), nn) / l2);
}

/* The same by way of the vertices mid, n of them inside the face from ka to kb: both faces get them,
 * with the UVs and colors the picture q has there. The lower of ka and kb is where f starts. */
int mesh_split_face_by(mesh *m, pl_arena *A, int f, int ka, int kb, const int *mid, int n, const facepic *q) {
    int fn = m->fn[f], i, k, n1, n2, nf, back = n && ka > kb;
    pl_mark mk = pl_arena_mark(A);
    int *p1 = PL_NEW(A, int, fn + n + 1), *p2 = PL_NEW(A, int, fn + n + 1), *s1 = PL_NEW(A, int, fn + n + 1), *s2 = PL_NEW(A, int, fn + n + 1);
    cattrs s = mesh_save_cattrs(m, A, f);
    if (back) { /* mid runs from kb to ka then */
        i = ka;
        ka = kb;
        kb = i;
    }
    if (n) s = cattrs_grow(A, &s, fn + n);
    for (i = 0; i < n; i++) facepic_mix(&s, fn + i, q, m->co[mid[i]]);
    n1 = 0;
    for (i = ka;; i = (i + 1) % fn) {
        s1[n1] = i;
        p1[n1++] = mesh_fv(m, f, i);
        if (i == kb) break;
    }
    for (i = 0; i < n; i++) { /* and back, from kb to ka */
        k = back ? i : n - 1 - i;
        s1[n1] = fn + k;
        p1[n1++] = mid[k];
    }
    n2 = 0;
    for (i = kb;; i = (i + 1) % fn) {
        s2[n2] = i;
        p2[n2++] = mesh_fv(m, f, i);
        if (i == ka) break;
    }
    for (i = 0; i < n; i++) {
        k = back ? n - 1 - i : i;
        s2[n2] = fn + k;
        p2[n2++] = mid[k];
    }
    nf = mesh_add_face(m, p2, n2, f);
    mesh_set_face_verts(m, f, p1, n1);
    mesh_put_cattrs(m, f, &s, s1);
    mesh_put_cattrs(m, nf, &s, s2);
    pl_arena_reset(A, mk);
    return nf;
}

/* Merge vertices: every vertex v with target[v] != v is replaced by target[v] (which must map to
 * itself). Repeated corners collapse, faces left with fewer than 3 corners and loose edges of
 * length 0 are removed, then merged vertices are deleted. */
void mesh_remap_verts(mesh *m, pl_arena *A, const int *target) {
    pl_mark mk = pl_arena_mark(A);
    uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1), *vdead = PL_NEW(A, uint8_t, m->nv + 1);
    uint8_t *wdead = PL_NEW(A, uint8_t, m->nw + 1);
    int f, k, i;
    /* edge flags move to the merged pair */
    {
        int n = m->nea;
        edge_attr *old = PL_NEW(A, edge_attr, n + 1);
        if (n > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n);
        m->nea = 0;
        for (i = 0; i < n; i++) {
            int a = target[old[i].a], b = target[old[i].b];
            if (a != b) mesh_set_edge_flags(m, a, b, old[i].flags, 0);
        }
    }
    for (f = 0; f < m->nf; f++) {
        int n = m->fn[f], j = 0, changed = 0;
        int *nv = PL_NEW(A, int, n + 1), *src = PL_NEW(A, int, n + 1);
        for (k = 0; k < n; k++) {
            int v = target[mesh_fv(m, f, k)];
            if (v != mesh_fv(m, f, k)) changed = 1;
            if (j > 0 && nv[j - 1] == v) continue;
            src[j] = k;
            nv[j++] = v;
        }
        while (j > 1 && nv[j - 1] == nv[0]) j--;
        if (!changed) continue;
        if (j < 3) fdead[f] = 1;
        else if (j == n) {
            memcpy(m->cv + m->fc[f], nv, sizeof(int) * (size_t)n);
            mesh_touch(m);
        } else {
            cattrs s = mesh_save_cattrs(m, A, f);
            mesh_set_face_verts(m, f, nv, j);
            mesh_put_cattrs(m, f, &s, src);
        }
    }
    for (i = 0; i < m->nw; i++) {
        int a = target[m->wire[2 * i]], b = target[m->wire[2 * i + 1]];
        if (a == b) wdead[i] = 1;
        m->wire[2 * i] = a < b ? a : b;
        m->wire[2 * i + 1] = a < b ? b : a;
    }
    for (i = 0; i < m->nv; i++) {
        if (target[i] != i) vdead[i] = 1;
        else if (m->vsel) {
        }
    }
    /* selected vertices that merged keep the survivor selected */
    if (m->selkind == K_VERT)
        for (i = 0; i < m->nv; i++)
            if (target[i] != i && m->vsel[i]) m->vsel[target[i]] = 1;
    mesh_delete(m, A, vdead, fdead, wdead, NULL, NULL);
    pl_arena_reset(A, mk);
}

/* Remove loose edges that are also face edges, that join a vertex to itself, or that repeat an
 * earlier loose edge (the first stays). */
void mesh_clean_wires(mesh *m, pl_arena *A) {
    int i, j, k = 0;
    mesh_adj(m);
    for (i = 0; i < m->nw; i++) {
        int e = mesh_edge(m, m->wire[2 * i], m->wire[2 * i + 1]), dup = 0;
        if (m->wire[2 * i] == m->wire[2 * i + 1]) continue;
        if (e >= 0 && mesh_edge_nfaces(m, e) > 0) continue;
        for (j = 0; j < k && !dup; j++) dup = m->wire[2 * j] == m->wire[2 * i] && m->wire[2 * j + 1] == m->wire[2 * i + 1];
        if (dup) continue;
        m->wire[2 * k] = m->wire[2 * i];
        m->wire[2 * k + 1] = m->wire[2 * i + 1];
        k++;
    }
    if (k != m->nw) {
        m->nw = k;
        mesh_touch(m);
    }
    (void)A;
}

/* Delete the vertices flagged in `cand` (sized to the current vertex count) that no face or loose
 * edge uses. Other unused vertices stay. */
void mesh_drop_unused_in(mesh *m, pl_arena *A, const uint8_t *cand) {
    pl_mark mk = pl_arena_mark(A);
    uint8_t *used = PL_NEW(A, uint8_t, m->nv + 1), *dead = PL_NEW(A, uint8_t, m->nv + 1);
    int i, k, any = 0;
    for (i = 0; i < m->nf; i++)
        for (k = 0; k < m->fn[i]; k++) used[mesh_fv(m, i, k)] = 1;
    for (i = 0; i < m->nw; i++) used[m->wire[2 * i]] = used[m->wire[2 * i + 1]] = 1;
    for (i = 0; i < m->nv; i++)
        if (cand[i] && !used[i]) {
            dead[i] = 1;
            any = 1;
        }
    if (any) mesh_delete(m, A, dead, NULL, NULL, NULL, NULL);
    pl_arena_reset(A, mk);
}

/* Region normal: the normalized sum of the Newell vectors of the faces, in face order. */
v3 region_normal(const mesh *m, const int *faces, int n) {
    double x = 0, y = 0, z = 0;
    int i;
    for (i = 0; i < n; i++) {
        v3 w = mesh_face_newell(m, faces[i]);
        x += w.x;
        y += w.y;
        z += w.z;
    }
    return v3_norm(V3(x, y, z));
}

/* Even-thickness offset directions for the vertices of a face set: the normalized sum of the
 * unit normals of the set's faces at the vertex, lengthened by 1 / max(min dot, 0.25) so walls
 * keep their thickness at corners. dirs is sized m->nv. */
void even_normals(const mesh *m, pl_arena *A, const int *faces, int n, v3 *dirs) {
    v3 *fnr = PL_NEW(A, v3, n + 1);
    double *mind = PL_NEW(A, double, m->nv + 1);
    v3 *sum = PL_NEW(A, v3, m->nv + 1);
    uint8_t *has = PL_NEW(A, uint8_t, m->nv + 1);
    int i, k;
    for (i = 0; i < n; i++) {
        fnr[i] = mesh_face_normal(m, faces[i]);
        for (k = 0; k < m->fn[faces[i]]; k++) {
            int v = mesh_fv(m, faces[i], k);
            sum[v] = v3_add(sum[v], fnr[i]);
            has[v] = 1;
        }
    }
    for (i = 0; i < m->nv; i++) {
        mind[i] = 1;
        dirs[i] = has[i] ? v3_norm(sum[i]) : V3(0, 0, 0);
    }
    for (i = 0; i < n; i++)
        for (k = 0; k < m->fn[faces[i]]; k++) {
            int v = mesh_fv(m, faces[i], k);
            double d = v3_dot(dirs[v], fnr[i]);
            if (d < mind[v]) mind[v] = d;
        }
    for (i = 0; i < m->nv; i++)
        if (has[i]) dirs[i] = v3_scale(dirs[i], 1 / (mind[i] > 0.25 ? mind[i] : 0.25));
}

/* ------------------------------------------------------------------ extrude */

/* Detach a region: duplicate the vertices on its boundary (and those shared with faces outside
 * it or loose edges) in order of first use by the region's faces, move the region onto the
 * copies, and build a side quad [a, b, b', a'] per boundary edge. Returns the side faces. */
static ivec detach_region(pl_ctx *c, const int *faces, int n, int *map) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1), *need = PL_NEW(A, uint8_t, m->nv + 1);
    bedge *bd;
    int nb, i, k, j;
    ivec sides;
    memset(&sides, 0, sizeof sides);
    for (i = 0; i < n; i++) in[faces[i]] = 1;
    nb = region_boundary(m, A, in, faces, n, &bd);
    if (nb == 0) pl_fail(c, "topology", "the selected faces form a closed surface with no border to extrude from");
    for (i = 0; i < nb; i++) need[bd[i].a] = need[bd[i].b] = 1;
    for (i = 0; i < m->nw; i++) need[m->wire[2 * i]] = need[m->wire[2 * i + 1]] = 1;
    for (i = 0; i < n; i++)
        for (k = 0; k < m->fn[faces[i]]; k++) {
            int v = mesh_fv(m, faces[i], k);
            for (j = m->vf_off[v]; j < m->vf_off[v + 1]; j++)
                if (!in[m->vf[j]]) need[v] = 1;
        }
    for (i = 0; i < m->nv; i++) map[i] = -1;
    for (i = 0; i < n; i++)
        for (k = 0; k < m->fn[faces[i]]; k++) {
            int v = mesh_fv(m, faces[i], k);
            if (need[v] && map[v] < 0) map[v] = mesh_add_vert(m, m->co[v]);
        }
    for (i = 0; i < n; i++) {
        int f = faces[i], fn = m->fn[f];
        int *nv = PL_NEW(A, int, fn);
        cattrs s = mesh_save_cattrs(m, A, f);
        for (k = 0; k < fn; k++) {
            int v = mesh_fv(m, f, k);
            nv[k] = map[v] >= 0 ? map[v] : v;
        }
        mesh_set_face_verts(m, f, nv, fn);
        mesh_put_cattrs(m, f, &s, NULL); /* the same corners, moved */
    }
    for (i = 0; i < nb; i++) {
        int q[4];
        q[0] = bd[i].a;
        q[1] = bd[i].b;
        q[2] = map[bd[i].b];
        q[3] = map[bd[i].a];
        iv_push(A, &sides, mesh_add_face(m, q, 4, bd[i].f));
    }
    return sides;
}

static void extrude_faces(pl_ctx *c, ivec fs) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *amt = opt(c, "amount");
    const char *mode = opt_str(c, "mode", "region");
    int *rid, nr, r, i, k;
    int *map = PL_NEW(A, int, m->nv + 4 * fs.n + 1024);
    ivec allsides, cap;
    memset(&allsides, 0, sizeof allsides);
    memset(&cap, 0, sizeof cap);
    if (!strcmp(mode, "individual")) {
        nr = fs.n;
        rid = PL_NEW(A, int, m->nf + 1);
        for (i = 0; i < m->nf; i++) rid[i] = -1;
        for (i = 0; i < fs.n; i++) rid[fs.a[i]] = i;
    } else {
        nr = mesh_find_regions(m, A, fs.a, fs.n, &rid);
    }
    for (r = 0; r < nr; r++) {
        ivec reg, sides;
        v3 n, *dirs = NULL;
        uint8_t *moved;
        memset(&reg, 0, sizeof reg);
        for (i = 0; i < fs.n; i++)
            if (rid[fs.a[i]] == r) iv_push(A, &reg, fs.a[i]);
        n = region_normal(m, reg.a, reg.n);
        if (!strcmp(mode, "normals") && amt->k == V_NUM) {
            dirs = PL_NEW(A, v3, m->nv + 1);
            even_normals(m, A, reg.a, reg.n, dirs);
        }
        map = PL_NEW(A, int, m->nv + 1);
        {
            int nv0 = m->nv, *src;
            sides = detach_region(c, reg.a, reg.n, map);
            /* a copy takes its direction from the vertex it was copied from */
            src = PL_NEW(A, int, m->nv + 1);
            for (i = 0; i < m->nv; i++) src[i] = i;
            for (i = 0; i < nv0; i++)
                if (map[i] >= 0) src[map[i]] = i;
            moved = PL_NEW(A, uint8_t, m->nv + 1);
            for (i = 0; i < reg.n; i++)
                for (k = 0; k < m->fn[reg.a[i]]; k++) {
                    int v = mesh_fv(m, reg.a[i], k);
                    if (moved[v]) continue;
                    moved[v] = 1;
                    if (amt->k == V_LIST) m->co[v] = v3_add(m->co[v], av_vec3(amt));
                    else if (dirs) m->co[v] = v3_add(m->co[v], v3_scale(dirs[src[v]], amt->u.n));
                    else m->co[v] = v3_add(m->co[v], v3_scale(n, amt->u.n));
                }
        }
        for (i = 0; i < sides.n; i++) iv_push(A, &allsides, sides.a[i]);
        for (i = 0; i < reg.n; i++) iv_push(A, &cap, reg.a[i]);
    }
    pl_set_group(c, "sides", K_FACE, allsides.a, allsides.n);
    pl_set_group(c, "cap", K_FACE, cap.a, cap.n);
    sel_faces(m, A, cap.a, cap.n);
}

/* Extrude boundary or loose edges by a vector. */
static void extrude_edges(pl_ctx *c) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *amt = opt(c, "amount");
    v3 off;
    ivec es = sel_edge_list(m, A);
    int *dup = PL_NEW(A, int, m->nv + 1), i, nwire = 0, nch, k;
    int *wires = PL_NEW(A, int, 2 * es.n + 2);
    ivec faces, outer;
    chain *ch;
    memset(&faces, 0, sizeof faces);
    memset(&outer, 0, sizeof outer);
    if (amt->k != V_LIST) pl_fail(c, "arguments", "extruding edges needs a vector, e.g. extrude [0, 0, 0.2]");
    off = av_vec3(amt);
    for (i = 0; i < m->nv; i++) dup[i] = -1;
#define DUP(v) (dup[v] >= 0 ? dup[v] : (dup[v] = mesh_add_vert(m, v3_add(m->co[v], off))))
    for (i = 0; i < es.n; i++) {
        int e = es.a[i], a0 = m->ev[2 * e], b0 = m->ev[2 * e + 1], nf = mesh_edge_nfaces(m, e);
        if (nf >= 2) pl_fail(c, "topology", "only border or loose edges can be extruded; extrude faces instead");
        if (nf == 1) {
            int f = m->ef[m->ef_off[e]], p, q, quad[4];
            if (mesh_face_has_directed(m, f, a0, b0)) {
                p = a0;
                q = b0;
            } else {
                p = b0;
                q = a0;
            }
            quad[0] = q;
            quad[1] = p;
            quad[2] = DUP(p);
            quad[3] = DUP(q);
            iv_push(A, &faces, mesh_add_face(m, quad, 4, f));
            iv_push(A, &outer, dup[p]);
            iv_push(A, &outer, dup[q]);
        } else {
            wires[2 * nwire] = a0;
            wires[2 * nwire + 1] = b0;
            nwire++;
        }
    }
    nch = chains_from_edges(A, wires, nwire, &ch);
    if (nch < 0) pl_fail(c, "topology", "the selected loose edges branch; extrude simple chains or loops");
    for (k = 0; k < nch; k++) {
        int *vs = ch[k].verts.a, nvs = ch[k].verts.n, rev = 0, cnt;
        if (ch[k].closed) {
            /* orient so the new faces point away from the loop's center */
            double x = 0, y = 0, z = 0, score = 0;
            v3 ctr;
            for (i = 0; i < nvs; i++) {
                x += m->co[vs[i]].x;
                y += m->co[vs[i]].y;
                z += m->co[vs[i]].z;
            }
            ctr = V3(x / nvs, y / nvs, z / nvs);
            for (i = 0; i < nvs; i++) {
                v3 a0 = m->co[vs[i]], b0 = m->co[vs[(i + 1) % nvs]];
                score += v3_dot(v3_cross(v3_sub(b0, a0), off), v3_sub(v3_mid(a0, b0), ctr));
            }
            rev = score < 0;
        }
        cnt = ch[k].closed ? nvs : nvs - 1;
        for (i = 0; i < cnt; i++) {
            int a0 = rev ? vs[(nvs - i) % nvs] : vs[i];
            int b0 = rev ? vs[(nvs - i - 1 + nvs) % nvs] : vs[(i + 1) % nvs];
            int quad[4];
            quad[0] = a0;
            quad[1] = b0;
            quad[2] = DUP(b0);
            quad[3] = DUP(a0);
            iv_push(A, &faces, mesh_add_face(m, quad, 4, -1));
            iv_push(A, &outer, dup[a0]);
            iv_push(A, &outer, dup[b0]);
        }
    }
#undef DUP
    mesh_clean_wires(m, A);
    pl_set_group(c, "sides", K_FACE, faces.a, faces.n);
    sel_edges(m, A, outer.a, outer.n / 2);
}

void op_extrude(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    if (m->selkind == K_EDGE || (m->selkind == K_VERT && sel_face_list(m, &c->scratch).n == 0)) {
        if (sel_edge_list(m, &c->scratch).n == 0) pl_fail(c, "selection", "extrude needs selected faces or edges");
        extrude_edges(c);
        return;
    }
    extrude_faces(c, need_faces(c, "extrude"));
}

/* ------------------------------------------------------------------ inset */

static void inset_region(pl_ctx *c, const int *faces, int n, double t, ivec *ring) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    cattrs *rim; /* the rim faces' UVs and colors, where a selected face has any, and which corner a is */
    int *at;
    uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1);
    bedge *bd;
    int nb, i, k;
    int *outi = PL_NEW(A, int, m->nv + 1), *inci = PL_NEW(A, int, m->nv + 1), *map = PL_NEW(A, int, m->nv + 1);
    for (i = 0; i < n; i++) in[faces[i]] = 1;
    nb = region_boundary(m, A, in, faces, n, &bd);
    if (nb == 0) pl_fail(c, "topology", "inset: the selected faces have no border");
    for (i = 0; i < m->nv; i++) outi[i] = inci[i] = map[i] = -1;
    for (i = 0; i < nb; i++) {
        if (outi[bd[i].a] >= 0 || inci[bd[i].b] >= 0) {
            plob_diag *d = pl_diag(c, PLOB_ERROR, "topology",
                                   "inset: the border of the selected faces touches itself here; inset the parts separately (individual: true)");
            pl_diag_elems(c, d, K_VERT, &bd[i].a, 1);
            longjmp(c->jb, 1);
        }
        outi[bd[i].a] = i;
        inci[bd[i].b] = i;
    }
    for (i = 0; i < nb; i++) {
        int v = bd[i].a, o = outi[v], ii = inci[v];
        v3 n1, n2, e1, e2, d1, d2, dir;
        double cs;
        if (ii < 0) pl_fail(c, "topology", "inset: the border is not a closed loop");
        n1 = mesh_face_normal(m, bd[ii].f);
        n2 = mesh_face_normal(m, bd[o].f);
        e1 = v3_norm(v3_sub(m->co[v], m->co[bd[ii].a]));
        e2 = v3_norm(v3_sub(m->co[bd[o].b], m->co[v]));
        d1 = v3_norm(v3_cross(n1, e1));
        d2 = v3_norm(v3_cross(n2, e2));
        dir = v3_add(d1, d2);
        if (v3_len(dir) < 1e-6) dir = d1;
        dir = v3_norm(dir);
        cs = v3_dot(dir, d1);
        if (cs < 0.2) cs = 0.2;
        map[v] = mesh_add_vert(m, v3_add(m->co[v], v3_scale(dir, t / cs)));
    }
    rim = PL_NEW(A, cattrs, nb + 1);
    at = PL_NEW(A, int, nb + 1);
    for (i = 0; i < n; i++) {
        int f = faces[i], fn = m->fn[f];
        int *nv = PL_NEW(A, int, fn);
        cattrs s = mesh_save_cattrs(m, A, f);
        facepic pic;
        int painted = s.has || s.layers;
        if (painted) facepic_take(m, A, f, &pic); /* it stays where it is while the corners move in it */
        for (k = 0; k < fn; k++) {
            int v = mesh_fv(m, f, k), o = outi[v];
            nv[k] = map[v] >= 0 ? map[v] : v;
            if (!painted) continue;
            if (map[v] >= 0) facepic_mix(&s, k, &pic, m->co[map[v]]);
            if (o >= 0 && bd[o].f == f && bd[o].b == mesh_fv(m, f, (k + 1) % fn)) { /* the rim along this edge */
                cattrs r = cattrs_grow(A, &pic.at, fn + 2);
                facepic_mix(&r, fn, &pic, m->co[map[bd[o].b]]);
                facepic_mix(&r, fn + 1, &pic, m->co[map[v]]);
                rim[o] = r;
                at[o] = k;
            }
        }
        mesh_set_face_verts(m, f, nv, fn);
        if (painted) mesh_put_cattrs(m, f, &s, NULL);
    }
    for (i = 0; i < nb; i++) {
        int q[4], src[4], g;
        q[0] = bd[i].a;
        q[1] = bd[i].b;
        q[2] = map[bd[i].b];
        q[3] = map[bd[i].a];
        g = mesh_add_face(m, q, 4, bd[i].f);
        if (rim[i].n) { /* its corners a and b, then the inner two */
            src[0] = at[i];
            src[1] = (at[i] + 1) % (rim[i].n - 2);
            src[2] = rim[i].n - 2;
            src[3] = rim[i].n - 1;
            mesh_put_cattrs(m, g, &rim[i], src);
        }
        iv_push(A, ring, g);
    }
}

void op_inset(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "inset"), ring;
    double t = opt_num(c, "thickness", 0);
    const value *depth = opt(c, "depth");
    int indiv = opt_bool(c, "individual", 0), *rid, nr, r, i, k;
    memset(&ring, 0, sizeof ring);
    if (indiv) {
        nr = fs.n;
        rid = PL_NEW(A, int, m->nf + 1);
        for (i = 0; i < m->nf; i++) rid[i] = -1;
        for (i = 0; i < fs.n; i++) rid[fs.a[i]] = i;
    } else nr = mesh_find_regions(m, A, fs.a, fs.n, &rid);
    for (r = 0; r < nr; r++) {
        ivec reg;
        v3 n;
        memset(&reg, 0, sizeof reg);
        for (i = 0; i < fs.n; i++)
            if (rid[fs.a[i]] == r) iv_push(A, &reg, fs.a[i]);
        n = region_normal(m, reg.a, reg.n);
        inset_region(c, reg.a, reg.n, t, &ring);
        if (depth) {
            uint8_t *done = PL_NEW(A, uint8_t, m->nv + 1);
            for (i = 0; i < reg.n; i++)
                for (k = 0; k < m->fn[reg.a[i]]; k++) {
                    int v = mesh_fv(m, reg.a[i], k);
                    if (done[v]) continue;
                    done[v] = 1;
                    m->co[v] = v3_add(m->co[v], v3_scale(n, depth->u.n));
                }
        }
        mesh_adj(m);
    }
    pl_set_group(c, "ring", K_FACE, ring.a, ring.n);
    pl_set_group(c, "inner", K_FACE, fs.a, fs.n);
    sel_faces(m, A, fs.a, fs.n);
}

/* ------------------------------------------------------------------ delete, duplicate, flip */

void op_delete(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const char *only = opt_str(c, "only", NULL);
    int kind = only ? (!strcmp(only, "faces") ? K_FACE : !strcmp(only, "edges") ? K_EDGE : K_VERT) : m->selkind;
    uint8_t *fdead = PL_NEW(A, uint8_t, m->nf + 1), *vdead = PL_NEW(A, uint8_t, m->nv + 1);
    uint8_t *wdead = PL_NEW(A, uint8_t, m->nw + 1), *cand = PL_NEW(A, uint8_t, m->nv + 1);
    uint8_t *used = PL_NEW(A, uint8_t, m->nv + 1);
    int i, k;
    if (sel_count(m) == 0) pl_fail(c, "selection", "delete needs a selection");
    mesh_adj(m);
    if (kind == K_FACE) {
        ivec fs = need_faces(c, "delete");
        for (i = 0; i < fs.n; i++) {
            fdead[fs.a[i]] = 1;
            for (k = 0; k < m->fn[fs.a[i]]; k++) cand[mesh_fv(m, fs.a[i], k)] = 1;
        }
    } else if (kind == K_EDGE) {
        ivec es = sel_edge_list(m, A);
        if (es.n == 0) pl_fail(c, "selection", "delete: no edges selected");
        for (i = 0; i < es.n; i++) {
            int e = es.a[i];
            for (k = m->ef_off[e]; k < m->ef_off[e + 1]; k++) fdead[m->ef[k]] = 1;
            cand[m->ev[2 * e]] = cand[m->ev[2 * e + 1]] = 1;
            for (k = 0; k < m->nw; k++)
                if (m->wire[2 * k] == m->ev[2 * e] && m->wire[2 * k + 1] == m->ev[2 * e + 1]) wdead[k] = 1;
        }
    } else {
        ivec vs = sel_vert_list(m, A);
        for (i = 0; i < vs.n; i++) {
            int v = vs.a[i];
            vdead[v] = 1;
            for (k = m->vf_off[v]; k < m->vf_off[v + 1]; k++) fdead[m->vf[k]] = 1;
        }
        for (i = 0; i < m->nf; i++)
            if (fdead[i])
                for (k = 0; k < m->fn[i]; k++) cand[mesh_fv(m, i, k)] = 1;
        for (k = 0; k < m->nw; k++)
            if (vdead[m->wire[2 * k]] || vdead[m->wire[2 * k + 1]]) wdead[k] = 1;
    }
    /* vertices of deleted elements that nothing else uses go too */
    for (i = 0; i < m->nf; i++)
        if (!fdead[i])
            for (k = 0; k < m->fn[i]; k++) used[mesh_fv(m, i, k)] = 1;
    for (i = 0; i < m->nw; i++)
        if (!wdead[i]) used[m->wire[2 * i]] = used[m->wire[2 * i + 1]] = 1;
    for (i = 0; i < m->nv; i++)
        if (cand[i] && !used[i]) vdead[i] = 1;
    mesh_delete(m, A, vdead, fdead, wdead, NULL, NULL);
    sel_clear(m, m->selkind);
}

void op_duplicate(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "duplicate");
    int *map = PL_NEW(A, int, m->nv + 1), i, k, f0 = m->nf, nv0 = m->nv;
    for (i = 0; i < m->nv; i++) map[i] = -1;
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) {
            int v = mesh_fv(m, fs.a[i], k);
            if (map[v] < 0) map[v] = mesh_add_vert(m, m->co[v]);
        }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f], nf;
        int *nv = PL_NEW(A, int, n);
        for (k = 0; k < n; k++) nv[k] = map[mesh_fv(m, f, k)];
        nf = mesh_add_face(m, nv, n, f);
        {
            cattrs s = mesh_save_cattrs(m, A, f);
            mesh_put_cattrs(m, nf, &s, NULL);
        }
    }
    /* edge flags of the copied edges: from the entries as they were before the copy */
    {
        int n0 = m->nea;
        edge_attr *old = PL_NEW(A, edge_attr, n0 + 1);
        if (n0 > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n0);
        for (i = 0; i < n0; i++) {
            int ea = old[i].a, eb = old[i].b;
            if (ea >= nv0 || eb >= nv0 || map[ea] < 0 || map[eb] < 0) continue;
            mesh_set_edge_flags(m, map[ea], map[eb], old[i].flags, 0);
        }
    }
    select_new_faces(c, f0);
}

/* Disconnect the selected faces from the rest where they are: the vertices they share with other
 * faces or loose edges get copies for them, in order of first use, keeping corners' UVs and
 * colors and the edges' flags. */
void op_split(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "split");
    int nv0 = m->nv, i, k, j;
    uint8_t *in = PL_NEW(A, uint8_t, m->nf + 1), *need = PL_NEW(A, uint8_t, nv0 + 1);
    int *map = PL_NEW(A, int, nv0 + 1);
    (void)a;
    (void)g;
    mesh_adj(m);
    for (i = 0; i < fs.n; i++) in[fs.a[i]] = 1;
    for (i = 0; i < m->nw; i++) need[m->wire[2 * i]] = need[m->wire[2 * i + 1]] = 1;
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) {
            int v = mesh_fv(m, fs.a[i], k);
            for (j = m->vf_off[v]; j < m->vf_off[v + 1]; j++)
                if (!in[m->vf[j]]) need[v] = 1;
        }
    for (i = 0; i < nv0; i++) map[i] = -2; /* -2: not used by the faces, -1: used, not copied */
    for (i = 0; i < fs.n; i++)
        for (k = 0; k < m->fn[fs.a[i]]; k++) {
            int v = mesh_fv(m, fs.a[i], k);
            if (map[v] == -2) map[v] = need[v] ? mesh_add_vert(m, m->co[v]) : -1;
        }
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f];
        int *nv = PL_NEW(A, int, n);
        cattrs s = mesh_save_cattrs(m, A, f);
        for (k = 0; k < n; k++) {
            int v = mesh_fv(m, f, k);
            nv[k] = map[v] >= 0 ? map[v] : v;
        }
        mesh_set_face_verts(m, f, nv, n);
        mesh_put_cattrs(m, f, &s, NULL);
    }
    /* edge flags: the split faces' edges keep theirs (CopyAttrs over the faces' vertices, one
     * without a copy mapping to itself); entries left on edges no longer there are dropped after
     * the step */
    {
        int n0 = m->nea;
        edge_attr *old = PL_NEW(A, edge_attr, n0 + 1);
        if (n0 > 0) memcpy(old, m->ea, sizeof(edge_attr) * (size_t)n0);
        for (i = 0; i < n0; i++) {
            int ea = old[i].a, eb = old[i].b, ma, mb;
            if (ea >= nv0 || eb >= nv0 || map[ea] == -2 || map[eb] == -2) continue;
            ma = map[ea] >= 0 ? map[ea] : ea;
            mb = map[eb] >= 0 ? map[eb] : eb;
            if (ma == ea && mb == eb) continue;
            mesh_set_edge_flags(m, ma, mb, old[i].flags, 0);
        }
    }
    sel_clear(m, K_FACE);
    for (i = 0; i < fs.n; i++) m->fsel[fs.a[i]] = 1;
}

void op_flip(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    ivec fs = need_faces(c, "flip");
    int i, k;
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f];
        int *v = m->cv + m->fc[f];
        for (k = 1; k < n - k; k++) {
            int t = v[k];
            v[k] = v[n - k];
            v[n - k] = t;
            mesh_swap_corners(m, m->fc[f] + k, m->fc[f] + n - k);
        }
    }
    mesh_touch(m);
}

/* ------------------------------------------------------------------ triangulate, poke, fill */

void op_triangulate(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "triangulate"), out;
    int i, t;
    memset(&out, 0, sizeof out);
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f], k, nf;
        int *tri = PL_NEW(A, int, 3 * n), *vs = PL_NEW(A, int, n), nt;
        cattrs s;
        if (n == 3) {
            iv_push(A, &out, f);
            continue;
        }
        memcpy(vs, mesh_fverts(m, f), sizeof(int) * (size_t)n);
        s = mesh_save_cattrs(m, A, f);
        nt = triangulate_face(m, f, tri, A);
        for (t = 1; t <= nt; t++) { /* T1 .. T(m-1) appended, then T0 into f */
            int tt = t % nt, v3i[3];
            for (k = 0; k < 3; k++) v3i[k] = vs[tri[3 * tt + k]];
            if (tt) nf = mesh_add_face(m, v3i, 3, f);
            else {
                mesh_set_face_verts(m, f, v3i, 3);
                nf = f;
            }
            mesh_put_cattrs(m, nf, &s, &tri[3 * tt]); /* each triangle keeps its corners' UVs and colors */
            iv_push(A, &out, nf);
        }
    }
    pl_sort_ints_asc(A, out.a, out.n);
    sel_faces(m, A, out.a, out.n);
}

/* connect (spec/operations.md): each face with exactly two selected corners that aren't
 * neighbours is split between them, both pieces keeping the face's UVs at their corners. */
void op_connect(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    const value *near = opt(c, "near");
    ivec of, vs = near ? pl_verts_near(c, "connect", near, &of) : need_verts(c, "connect");
    uint8_t *in = PL_NEW(A, uint8_t, m->nv + 1);
    int nf0 = m->nf, faces = near && m->selkind == K_FACE, f, k, *pairs = PL_NEW(A, int, 2 * nf0 + 2), np = 0;
    if (near && near->u.l->n != 2) pl_fail(c, "arguments", "connect near: takes two points, the corners to connect");
    for (k = 0; k < vs.n; k++) in[vs.a[k]] = 1;
    for (f = 0; f < nf0; f++) {
        int n = m->fn[f], k1 = -1, k2 = -1, cnt = 0;
        for (k = 0; k < n; k++)
            if (in[mesh_fv(m, f, k)]) {
                if (cnt == 0) k1 = k;
                else k2 = k;
                cnt++;
            }
        if (cnt < 2) continue;
        if (cnt > 2) pl_fail(c, "topology", "a face has %d selected corners: connect splits a face between exactly two", cnt);
        if (k2 - k1 == 1 || (k1 == 0 && k2 == n - 1)) continue; /* already an edge */
        if (!pl_line_inside(m, f, k1, k2)) continue;            /* across the hollow of an L */
        pairs[2 * np] = mesh_fv(m, f, k1);
        pairs[2 * np + 1] = mesh_fv(m, f, k2);
        np++;
        k = faces && m->fsel[f];
        mesh_split_face(m, A, f, k1, k2); /* f: corners k1 .. k2; the new face: k2 .. k1 */
        if (faces) m->fsel[m->nf - 1] = (uint8_t)k; /* near: leaves the selection as it is */
    }
    if (!np) pl_fail(c, "topology", near ? "no face has both corners with the line between them inside it"
                                             : "no face has two selected corners with the line between them inside it");
    if (!near) sel_edges(m, A, pairs, np);
}

/* A corner's attributes, from a face's saved ones: UVs (every layer) and color. */
static void put_corner(mesh *m, int c, const cattrs *s, int k) {
    int j;
    for (j = 0; j < 2; j++) m->cuv[2 * c + j] = s->uv[2 * k + j];
    for (j = 0; j < 4; j++) m->ccol[4 * c + j] = s->col[4 * k + j];
    for (j = 1; j < s->nuvl && j < m->nuvl; j++) {
        m->luv[j][2 * c] = s->luv[2 * s->n * j + 2 * k];
        m->luv[j][2 * c + 1] = s->luv[2 * s->n * j + 2 * k + 1];
    }
}

/* Whether corner kf of saved face sf and corner kg of sg carry the same attributes. */
static int same_corner(const cattrs *sf, int kf, const cattrs *sg, int kg) {
    int j;
    for (j = 0; j < 2; j++)
        if (sf->uv[2 * kf + j] != sg->uv[2 * kg + j]) return 0;
    for (j = 0; j < 4; j++)
        if (sf->col[4 * kf + j] != sg->col[4 * kg + j]) return 0;
    for (j = 1; j < sf->nuvl; j++)
        if (sf->luv[2 * sf->n * j + 2 * kf] != sg->luv[2 * sg->n * j + 2 * kg] ||
            sf->luv[2 * sf->n * j + 2 * kf + 1] != sg->luv[2 * sg->n * j + 2 * kg + 1])
            return 0;
    return 1;
}

/* spec/operations.md rotateEdge: the two faces of an edge become one loop around them, cut again
 * between the corners a step on from the edge's ends (an editor's rotate edge). */
void op_rotate_edge(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    int ccw = opt_bool(c, "ccw", 0), i, np;
    ivec es;
    int *pairs, *out;
    mesh_adj(m);
    es = sel_edge_list(m, A);
    if (es.n == 0) pl_fail(c, "selection", "rotateEdge needs selected edges");
    pairs = PL_NEW(A, int, 2 * es.n);
    out = PL_NEW(A, int, 2 * es.n);
    for (i = 0; i < es.n; i++) { /* by vertex pairs: the faces change as edges turn */
        pairs[2 * i] = m->ev[2 * es.a[i]];
        pairs[2 * i + 1] = m->ev[2 * es.a[i] + 1];
    }
    np = es.n;
    for (i = 0; i < np; i++) {
        int va = pairs[2 * i], vb = pairs[2 * i + 1], e, f, h, nf, nh, n, kf = -1, kh = -1, k, p, q, keep, nx, ny;
        int *loop, *srcface, *srck, *xs, *ys;
        cattrs sf, sh;
        mesh_adj(m);
        e = mesh_edge(m, va, vb);
        if (e < 0 || mesh_edge_nfaces(m, e) != 2)
            pl_fail(c, "topology", "rotateEdge: edge %d-%d doesn't have two faces to turn between", va, vb);
        f = m->ef[m->ef_off[e]];
        h = m->ef[m->ef_off[e] + 1];
        nf = m->fn[f];
        nh = m->fn[h];
        for (k = 0; k < nf && kf < 0; k++)
            if ((mesh_fv(m, f, k) == va && mesh_fv(m, f, (k + 1) % nf) == vb) ||
                (mesh_fv(m, f, k) == vb && mesh_fv(m, f, (k + 1) % nf) == va))
                kf = k;
        va = mesh_fv(m, f, kf); /* f runs a -> b */
        vb = mesh_fv(m, f, (kf + 1) % nf);
        for (k = 0; k < nh && kh < 0; k++)
            if (mesh_fv(m, h, k) == vb && mesh_fv(m, h, (k + 1) % nh) == va) kh = k;
        if (kh < 0) pl_fail(c, "topology", "rotateEdge: the faces of edge %d-%d face opposite ways", va, vb);
        sf = mesh_save_cattrs(m, A, f);
        sh = mesh_save_cattrs(m, A, h);
        n = nf + nh - 2;
        loop = PL_NEW(A, int, n);
        srcface = PL_NEW(A, int, n);
        srck = PL_NEW(A, int, n);
        /* a, then h's corners after a up to before b, then b, then f's after b up to before a */
        loop[0] = va;
        srcface[0] = 0;
        srck[0] = kf;
        for (k = 2; k < nh; k++) {
            loop[k - 1] = mesh_fv(m, h, (kh + k) % nh);
            srcface[k - 1] = 1;
            srck[k - 1] = (kh + k) % nh;
        }
        loop[nh - 1] = vb;
        srcface[nh - 1] = 0;
        srck[nh - 1] = (kf + 1) % nf;
        for (k = 2; k < nf; k++) {
            loop[nh + k - 2] = mesh_fv(m, f, (kf + k) % nf);
            srcface[nh + k - 2] = 0;
            srck[nh + k - 2] = (kf + k) % nf;
        }
        p = ccw ? 1 : nh - 2;
        q = ccw ? nh : n - 1;
        if (mesh_edge(m, loop[p], loop[q]) >= 0)
            pl_fail(c, "topology", "rotateEdge: turning edge %d-%d would join %d and %d, which are joined already", va, vb,
                    loop[p], loop[q]);
        keep = sf.has == sh.has && sf.layers == sh.layers && same_corner(&sf, kf, &sh, (kh + 1) % nh) &&
               same_corner(&sf, (kf + 1) % nf, &sh, kh);
        nx = q - p + 1;
        ny = n - q + p + 1;
        xs = PL_NEW(A, int, nx);
        ys = PL_NEW(A, int, ny);
        for (k = 0; k < nx; k++) xs[k] = p + k;
        for (k = 0; k < ny; k++) ys[k] = (q + k) % n;
        {
            int *vx = PL_NEW(A, int, nx), *vy = PL_NEW(A, int, ny);
            for (k = 0; k < nx; k++) vx[k] = loop[xs[k]];
            for (k = 0; k < ny; k++) vy[k] = loop[ys[k]];
            mesh_set_face_verts(m, f, vx, nx);
            mesh_set_face_verts(m, h, vy, ny);
        }
        for (k = 0; k < nx; k++) put_corner(m, m->fc[f] + k, srcface[xs[k]] ? &sh : &sf, srck[xs[k]]);
        for (k = 0; k < ny; k++) put_corner(m, m->fc[h] + k, srcface[ys[k]] ? &sh : &sf, srck[ys[k]]);
        m->fflags[f] = (m->fflags[f] & ~(uint32_t)FF_CORNER) | (keep ? sf.has : 0);
        m->fflags[h] = (m->fflags[h] & ~(uint32_t)FF_CORNER) | (keep ? sf.has : 0);
        m->fuvl[f] = keep ? sf.layers : 0;
        m->fuvl[h] = keep ? sf.layers : 0;
        mesh_set_edge_flags(m, va, vb, 0, ~(uint32_t)0);
        out[2 * i] = loop[p];
        out[2 * i + 1] = loop[q];
    }
    sel_edges(m, A, out, np);
}

void op_poke(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec fs = need_faces(c, "poke"), out;
    double off = opt_num(c, "offset", 0);
    int i, k;
    memset(&out, 0, sizeof out);
    for (i = 0; i < fs.n; i++) {
        int f = fs.a[i], n = m->fn[f], ctr, nf;
        int *vs = PL_NEW(A, int, n), tri[3], src[3];
        cattrs s = mesh_save_cattrs(m, A, f), with = cattrs_grow(A, &s, n + 1);
        v3 p = v3_add(mesh_face_center(m, f), v3_scale(mesh_face_normal(m, f), off));
        cattrs_mean(&with, n, n);
        memcpy(vs, mesh_fverts(m, f), sizeof(int) * (size_t)n);
        ctr = mesh_add_vert(m, p);
        for (k = 1; k < n; k++) {
            tri[0] = ctr;
            tri[1] = vs[k];
            tri[2] = vs[(k + 1) % n];
            nf = mesh_add_face(m, tri, 3, f);
            src[0] = n; /* the center, then the corners */
            src[1] = k;
            src[2] = (k + 1) % n;
            mesh_put_cattrs(m, nf, &with, src);
            iv_push(A, &out, nf);
        }
        tri[0] = ctr;
        tri[1] = vs[0];
        tri[2] = vs[1];
        mesh_set_face_verts(m, f, tri, 3);
        src[0] = n;
        src[1] = 0;
        src[2] = 1;
        mesh_put_cattrs(m, f, &with, src);
        iv_push(A, &out, f);
    }
    pl_sort_ints_asc(A, out.a, out.n);
    sel_faces(m, A, out.a, out.n);
}

/* Should a face on this closed loop run it backwards? Opposite to a face already on its first
 * edge; for a loop with no faces there, so that the dominant component of its Newell vector
 * (z, then y, then x on ties) is positive. */
static int loop_reversed(mesh *m, pl_arena *A, const int *vs, int n) {
    int e = mesh_edge(m, vs[0], vs[1]), i;
    if (e >= 0 && mesh_edge_nfaces(m, e) == 1) return mesh_face_has_directed(m, m->ef[m->ef_off[e]], vs[0], vs[1]);
    {
        v3 *pts = PL_NEW(A, v3, n), nn;
        double ax, ay, az, dom;
        for (i = 0; i < n; i++) pts[i] = m->co[vs[i]];
        nn = newell_of(pts, n);
        ax = dm_abs(nn.x);
        ay = dm_abs(nn.y);
        az = dm_abs(nn.z);
        dom = (az >= ax && az >= ay) ? nn.z : (ay >= ax ? nn.y : nn.x);
        return dom < 0;
    }
}

static int cmp_f64(const void *ctx, int i, int j) {
    const double *k = (const double *)ctx;
    return k[i] < k[j] ? -1 : k[i] > k[j];
}

/* The selected vertices, one of each place, in *vs, in order round their middle from the lowest: the corners of
 * the face an editor makes of picked vertices. */
static void fill_round(pl_ctx *c, ivec *vs) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec all = sel_vert_list(m, A);
    v3 mid, a, n = V3(0, 0, 0);
    double *angle, best = 0;
    int i, j, *order;
    memset(vs, 0, sizeof *vs);
    for (i = 0; i < all.n; i++) {
        for (j = 0; j < vs->n && v3_len2(v3_sub(m->co[all.a[i]], m->co[vs->a[j]])) > 1e-12; j++) {}
        if (j == vs->n) iv_push(A, vs, all.a[i]);
    }
    if (vs->n < 3) pl_fail(c, "selection", "fill: a face needs three corners: %d selected", vs->n);
    mid = sel_pivot_point(c, "median", vs->a, vs->n);
    a = v3_sub(m->co[vs->a[0]], mid);
    for (i = 1; i < vs->n; i++) {
        v3 x = v3_cross(a, v3_sub(m->co[vs->a[i]], mid));
        if (v3_len2(x) > best) best = v3_len2(x), n = x;
    }
    if (best < 1e-16) pl_fail(c, "topology", "fill: the selected vertices are in a row");
    n = v3_norm(n);
    angle = PL_NEW(A, double, vs->n);
    order = PL_NEW(A, int, vs->n);
    for (i = 0; i < vs->n; i++) {
        v3 d = v3_sub(m->co[vs->a[i]], mid);
        double t = i ? dm_atan2d(v3_dot(v3_cross(a, d), n), v3_dot(a, d)) : 0;
        angle[i] = t < 0 ? t + 360 : t;
        order[i] = i;
    }
    pl_sort_ints(A, order, vs->n, cmp_f64, angle);
    for (i = 0; i < vs->n; i++) order[i] = vs->a[order[i]];
    memcpy(vs->a, order, sizeof(int) * (size_t)vs->n);
}

/* One face through all the selected vertices, for those the edges between them don't join into one loop: turned like
 * the first face it gets an edge of. */
static void fill_vertices(pl_ctx *c) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec vs;
    int i, f0 = m->nf, like = -1, rev = 0, *fv;
    fill_round(c, &vs);
    mesh_adj(m);
    for (i = 0; i < vs.n; i++) {
        int p = vs.a[i], q = vs.a[(i + 1) % vs.n], e = mesh_edge(m, p, q), nf = e >= 0 ? mesh_edge_nfaces(m, e) : 0;
        if (nf > 1) pl_fail(c, "topology", "fill: the edge between two of the vertices already has two faces");
        if (nf == 1 && like < 0) {
            like = m->ef[m->ef_off[e]];
            rev = mesh_face_has_directed(m, like, p, q);
        }
    }
    if (like < 0) rev = loop_reversed(m, A, vs.a, vs.n);
    fv = PL_NEW(A, int, vs.n);
    for (i = 0; i < vs.n; i++) fv[i] = rev ? vs.a[(vs.n - i) % vs.n] : vs.a[i];
    mesh_add_face(m, fv, vs.n, like);
    mesh_clean_wires(m, A);
    select_new_faces(c, f0);
}

/* Whether some selected vertex is on none of the chains, nor where a vertex of them is. */
static int fill_leaves_out(mesh *m, pl_arena *A, const chain *ch, int nch) {
    ivec all = sel_vert_list(m, A);
    int i, j, k;
    for (i = 0; i < all.n; i++) {
        int on = 0;
        for (k = 0; k < nch && !on; k++)
            for (j = 0; j < ch[k].verts.n && !on; j++)
                on = v3_len2(v3_sub(m->co[all.a[i]], m->co[ch[k].verts.a[j]])) <= 1e-12;
        if (!on) return 1;
    }
    return 0;
}

/* Close loops of selected border/loose edges with one face each, and open chains with an edge between
 * their ends. Vertices name the edges between them, those with two faces not meant, or else the corners of one face. */
void op_fill(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec es = sel_edge_list(m, A), made;
    int *pairs = PL_NEW(A, int, 2 * es.n + 2), i, nch, k, f0 = m->nf, verts = m->selkind == K_VERT;
    chain *ch;
    memset(&made, 0, sizeof made);
    if (es.n == 0 && verts && sel_count(m) > 0) {
        fill_vertices(c);
        return;
    }
    if (es.n == 0) pl_fail(c, "selection", "fill needs selected edges round a hole");
    for (i = k = 0; i < es.n; i++) {
        int e = es.a[i];
        if (mesh_edge_nfaces(m, e) > 1) {
            if (m->selkind == K_VERT) continue;
            pl_fail(c, "topology", "fill: a selected edge already has two faces");
        }
        pairs[2 * k] = m->ev[2 * e];
        pairs[2 * k++ + 1] = m->ev[2 * e + 1];
    }
    if (k == 0 && verts) {
        fill_vertices(c);
        return;
    }
    nch = chains_from_edges(A, pairs, k, &ch);
    if (nch < 0) pl_fail(c, "topology", "fill: the selected edges branch");
    for (k = i = 0; k < nch; k++) i += ch[k].verts.n < 3 || (nch > 1 && !ch[k].closed);
    if (verts && (i || fill_leaves_out(m, A, ch, nch))) {
        fill_vertices(c);
        return;
    }
    for (k = 0; k < nch; k++) {
        int n = ch[k].verts.n, *vs = ch[k].verts.a, rev = 0;
        int *fv = PL_NEW(A, int, n);
        int close = n < 3 ? -1 : mesh_edge(m, vs[n - 1], vs[0]);
        if (n < 3) pl_fail(c, "topology", "fill: a face needs three corners, and two of the selected are by themselves");
        if (!ch[k].closed && close >= 0 && mesh_edge_nfaces(m, close) > 1)
            pl_fail(c, "topology", "fill: the edge between the ends of the selected ones already has two faces");
        /* orientation: opposite to the faces already on the loop's edges; for loose loops, the
         * winding whose normal's largest component is positive */
        rev = loop_reversed(m, A, vs, n);
        for (i = 0; i < n; i++) fv[i] = rev ? vs[(n - i) % n] : vs[i];
        {
            int like = -1, e = mesh_edge(m, vs[0], vs[1]);
            if (e >= 0 && mesh_edge_nfaces(m, e) == 1) like = m->ef[m->ef_off[e]];
            iv_push(A, &made, mesh_add_face(m, fv, n, like));
        }
    }
    mesh_clean_wires(m, A);
    select_new_faces(c, f0);
}

/* ------------------------------------------------------------------ merge, collapse, weld */

void op_merge(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec vs = need_verts(c, "merge");
    const char *at = opt_str(c, "at", "center");
    int *target = PL_NEW(A, int, m->nv + 1), *twin = NULL, i, keep, nk;
    v3 p;
    if (vs.n < 2) pl_fail(c, "selection", "merge needs at least two vertices");
    if (!strcmp(at, "first")) p = m->co[vs.a[0]];
    else if (!strcmp(at, "last")) p = m->co[vs.a[vs.n - 1]];
    else if (!strcmp(at, "cursor")) p = c->cursor;
    else p = sel_pivot_point(c, "median", vs.a, vs.n);
    keep = vs.a[0];
    for (i = 0; i < m->nv; i++) target[i] = i;
    if (c->sym_axis >= 0) {
        /* mirror editing: one side's merge is made on the other side too (spec: merge) */
        uint8_t *in = PL_NEW(A, uint8_t, m->nv + 1);
        twin = PL_NEW(A, int, m->nv + 1);
        mesh_adj(m);
        pl_mirror_twins(c, c->sym_axis, c->sym_at, twin);
        for (i = 0; i < vs.n; i++) in[vs.a[i]] = 1;
        for (i = 0; i < vs.n && twin; i++)
            if (twin[vs.a[i]] < 0 || in[twin[vs.a[i]]]) twin = NULL;
    }
    for (i = 0; i < vs.n; i++) target[vs.a[i]] = keep;
    if (twin) {
        int mk = twin[vs.a[0]];
        v3 q = p;
        for (i = 1; i < vs.n; i++)
            if (twin[vs.a[i]] < mk) mk = twin[vs.a[i]];
        for (i = 0; i < vs.n; i++) target[twin[vs.a[i]]] = mk;
        v3_setcomp(&q, c->sym_axis, c->sym_at + (c->sym_at - v3_comp(p, c->sym_axis)));
        m->co[mk] = q;
    }
    m->co[keep] = p;
    nk = keep; /* less the merged vertices below it, which the deletion removes */
    for (i = 0; i < keep; i++)
        if (target[i] != i) nk--;
    mesh_remap_verts(m, A, target);
    mesh_clean_wires(m, A);
    sel_verts(m, A, &nk, 1);
}

void op_collapse(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec vs = need_verts(c, "collapse");
    uint8_t *sel = PL_NEW(A, uint8_t, m->nv + 1);
    int *grp = PL_NEW(A, int, m->nv + 1), *target = PL_NEW(A, int, m->nv + 1), *stack = PL_NEW(A, int, m->nv + 1);
    int i, ng = 0, k, *along = NULL; /* by edge: selected */
    mesh_adj(m);
    if (m->selkind != K_VERT) {
        ivec es = sel_edge_list(m, A);
        along = PL_NEW(A, int, m->ne + 1);
        for (i = 0; i < es.n; i++) along[es.a[i]] = 1;
    }
    for (i = 0; i < m->nv; i++) {
        grp[i] = -1;
        target[i] = i;
    }
    for (i = 0; i < vs.n; i++) sel[vs.a[i]] = 1;
    for (i = 0; i < vs.n; i++) {
        int s = vs.a[i], sp = 0;
        ivec members;
        if (grp[s] >= 0) continue;
        memset(&members, 0, sizeof members);
        grp[s] = ng;
        stack[sp++] = s;
        while (sp) {
            int u = stack[--sp];
            iv_push(A, &members, u);
            for (k = m->ve_off[u]; k < m->ve_off[u + 1]; k++) {
                int e = m->ve[k], o = m->ev[2 * e] == u ? m->ev[2 * e + 1] : m->ev[2 * e];
                if (sel[o] && grp[o] < 0 && (!along || along[e])) {
                    grp[o] = ng;
                    stack[sp++] = o;
                }
            }
        }
        pl_sort_ints_asc(A, members.a, members.n);
        m->co[members.a[0]] = sel_pivot_point(c, "median", members.a, members.n);
        for (k = 0; k < members.n; k++) target[members.a[k]] = members.a[0];
        ng++;
    }
    {
        /* select the survivors: mark them before the merge renumbers vertices */
        uint8_t *keep = PL_NEW(A, uint8_t, m->nv + 1);
        for (i = 0; i < m->nv; i++) keep[i] = target[i] == i && sel[i];
        sel_clear(m, K_VERT);
        for (i = 0; i < m->nv; i++) m->vsel[i] = keep[i];
        mesh_remap_verts(m, A, target);
    }
    mesh_clean_wires(m, A);
}

static int cmp_x(const void *ctx, int a, int b) {
    const v3 *co = (const v3 *)ctx;
    return co[a].x < co[b].x ? -1 : co[a].x > co[b].x;
}

/* Weld: in ascending vertex order, every later selected vertex within `distance` of an unmerged
 * vertex merges into it (keeping the earlier vertex's position). Works on the selection, or on
 * everything when nothing is selected. */
void op_weld(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    double d = opt_num(c, "distance", 0.0001), d2 = d * d;
    ivec vs = sel_vert_list(m, A);
    int *target = PL_NEW(A, int, m->nv + 1), *ord, i, j, merged = 0;
    if (d < 0) pl_fail(c, "arguments", "distance can't be negative");
    if (vs.n == 0) {
        for (i = 0; i < m->nv; i++) iv_push(A, &vs, i);
    }
    for (i = 0; i < m->nv; i++) target[i] = i;
    ord = PL_NEW(A, int, vs.n + 1);
    memcpy(ord, vs.a, sizeof(int) * (size_t)vs.n);
    pl_sort_ints(A, ord, vs.n, cmp_x, m->co);
    /* candidates are found through the x-sorted order, but merging follows index order */
    {
        int *pos = PL_NEW(A, int, m->nv + 1);
        for (i = 0; i < vs.n; i++) pos[ord[i]] = i;
        for (i = 0; i < vs.n; i++) {
            int v = vs.a[i], p = pos[v];
            if (target[v] != v) continue;
            for (j = p + 1; j < vs.n && m->co[ord[j]].x - m->co[v].x <= d; j++) {
                int w = ord[j];
                if (w > v && target[w] == w && v3_len2(v3_sub(m->co[w], m->co[v])) <= d2) {
                    target[w] = v;
                    merged++;
                }
            }
            for (j = p - 1; j >= 0 && m->co[v].x - m->co[ord[j]].x <= d; j--) {
                int w = ord[j];
                if (w > v && target[w] == w && v3_len2(v3_sub(m->co[w], m->co[v])) <= d2) {
                    target[w] = v;
                    merged++;
                }
            }
        }
    }
    if (merged) {
        mesh_remap_verts(m, A, target);
        mesh_clean_wires(m, A);
    }
}

/* Grid fill: one closed border loop, read as a rectangle whose corners are its four sharpest
 * turns (ties: earlier in the loop), filled with a Coons-patch grid of quads. Opposite sides
 * need equal edge counts. */
void op_grid_fill(pl_ctx *c, const value *a, const uint8_t *g) {
    mesh *m = &c->m;
    pl_arena *A = &c->scratch;
    ivec es = sel_edge_list(m, A);
    int *pairs = PL_NEW(A, int, 2 * es.n + 2), i, j, nch, n, rev = 0, corners[4], k, l, f0 = m->nf;
    int *lp, *G;
    double *turn;
    chain *ch;
    if (es.n == 0) pl_fail(c, "selection", "gridFill needs a selected border loop");
    for (i = 0; i < es.n; i++) {
        int e = es.a[i];
        if (mesh_edge_nfaces(m, e) > 1) pl_fail(c, "topology", "gridFill: a selected edge already has two faces");
        pairs[2 * i] = m->ev[2 * e];
        pairs[2 * i + 1] = m->ev[2 * e + 1];
    }
    nch = chains_from_edges(A, pairs, es.n, &ch);
    if (nch != 1 || !ch[0].closed) pl_fail(c, "topology", "gridFill needs exactly one closed loop of selected edges");
    n = ch[0].verts.n;
    rev = loop_reversed(m, A, ch[0].verts.a, n);
    lp = PL_NEW(A, int, n);
    for (i = 0; i < n; i++) lp[i] = rev ? ch[0].verts.a[(n - i) % n] : ch[0].verts.a[i];
    turn = PL_NEW(A, double, n);
    for (i = 0; i < n; i++) {
        v3 din = v3_norm(v3_sub(m->co[lp[i]], m->co[lp[(i + n - 1) % n]]));
        v3 dout = v3_norm(v3_sub(m->co[lp[(i + 1) % n]], m->co[lp[i]]));
        double d = v3_dot(din, dout);
        if (d > 1) d = 1;
        if (d < -1) d = -1;
        turn[i] = dm_acosd(d);
    }
    for (k = 0; k < 4; k++) {
        int best = -1;
        for (i = 0; i < n; i++) {
            int used = 0;
            for (j = 0; j < k; j++) used |= corners[j] == i;
            if (!used && (best < 0 || turn[i] > turn[best])) best = i;
        }
        corners[k] = best;
    }
    pl_sort_ints_asc(A, corners, 4);
    k = corners[1] - corners[0];
    l = corners[2] - corners[1];
    if (corners[3] - corners[2] != k || n - corners[3] + corners[0] != l)
        pl_fail(c, "topology", "gridFill: opposite sides of the loop need equal edge counts (found %d, %d, %d, %d)", k, l,
                corners[3] - corners[2], n - corners[3] + corners[0]);
    G = PL_NEW(A, int, (k + 1) * (l + 1));
#define GG(ii, jj) G[(ii) * (l + 1) + (jj)]
    for (i = 0; i <= k; i++) {
        GG(i, 0) = lp[(corners[0] + i) % n];
        GG(i, l) = lp[(corners[0] + 2 * k + l - i) % n];
    }
    for (j = 0; j <= l; j++) {
        GG(k, j) = lp[(corners[0] + k + j) % n];
        GG(0, j) = lp[(corners[0] + 2 * k + 2 * l - j) % n];
    }
    for (i = 1; i < k; i++)
        for (j = 1; j < l; j++) {
            double u = (double)i / k, v = (double)j / l;
            v3 *co = m->co;
            v3 p = v3_scale(co[GG(i, 0)], 1 - v);
            p = v3_add(p, v3_scale(co[GG(i, l)], v));
            p = v3_add(p, v3_scale(co[GG(0, j)], 1 - u));
            p = v3_add(p, v3_scale(co[GG(k, j)], u));
            p = v3_sub(p, v3_scale(co[GG(0, 0)], (1 - u) * (1 - v)));
            p = v3_sub(p, v3_scale(co[GG(k, 0)], u * (1 - v)));
            p = v3_sub(p, v3_scale(co[GG(0, l)], (1 - u) * v));
            p = v3_sub(p, v3_scale(co[GG(k, l)], u * v));
            GG(i, j) = mesh_add_vert(m, p);
        }
    {
        int like = -1, e = mesh_edge(m, lp[0], lp[1]);
        if (e >= 0 && mesh_edge_nfaces(m, e) == 1) like = m->ef[m->ef_off[e]];
        for (i = 0; i < k; i++)
            for (j = 0; j < l; j++) {
                int q[4];
                q[0] = GG(i, j);
                q[1] = GG(i + 1, j);
                q[2] = GG(i + 1, j + 1);
                q[3] = GG(i, j + 1);
                mesh_add_face(m, q, 4, like);
            }
    }
#undef GG
    mesh_clean_wires(m, A);
    select_new_faces(c, f0);
}
