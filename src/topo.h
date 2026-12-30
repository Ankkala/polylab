/* Topology helpers shared by the operation files. */
#ifndef PLOB_TOPO_H
#define PLOB_TOPO_H

#include "internal.h"

typedef struct bedge {
    int a, b, f; /* directed as in face f */
} bedge;

PLOB_INTERNAL int region_boundary(mesh *m, pl_arena *A, const uint8_t *in, const int *faces, int n, bedge **out);
PLOB_INTERNAL void mesh_insert_edge_verts(mesh *m, pl_arena *A, int a, int b, const int *vs, const double *ts, int n);
PLOB_INTERNAL int mesh_split_face(mesh *m, pl_arena *A, int f, int ka, int kb);
/* Whether the line between corners ka and kb of face f runs inside it, past no other corner (ops_cut.c). */
PLOB_INTERNAL int pl_line_inside(const mesh *m, int f, int ka, int kb);
typedef struct facepic { /* a face's picture: its corners, their attributes and its triangles */
    v3 *co;
    cattrs at;
    int *tri, nt;
} facepic;
PLOB_INTERNAL void facepic_take(const mesh *m, pl_arena *A, int f, facepic *q);
PLOB_INTERNAL void facepic_mix(cattrs *s, int k, const facepic *q, v3 p); /* corner k of s: the picture at p */
PLOB_INTERNAL int mesh_split_face_by(mesh *m, pl_arena *A, int f, int ka, int kb, const int *mid, int n, const facepic *q);
PLOB_INTERNAL void mesh_remap_verts(mesh *m, pl_arena *A, const int *target);
PLOB_INTERNAL void mesh_clean_wires(mesh *m, pl_arena *A);
PLOB_INTERNAL void mesh_drop_unused_in(mesh *m, pl_arena *A, const uint8_t *cand);
PLOB_INTERNAL uint8_t *pl_cut_by_plane(pl_ctx *c, const uint8_t *in, v3 o, v3 n, int axis, const char *op, double **dist); /* ops_cut.c */
PLOB_INTERNAL v3 region_normal(const mesh *m, const int *faces, int n);
PLOB_INTERNAL void even_normals(const mesh *m, pl_arena *A, const int *faces, int n, v3 *dirs);
PLOB_INTERNAL int triangulate_face(const mesh *m, int f, int *out_tris, pl_arena *A);
PLOB_INTERNAL void corner_normals(const mesh *m, pl_arena *A, v3 *out);
/* Render-ready triangles (spec/output.md): output vertices, triangles and tangents, allocated in A;
 * cmap (m->nc entries) gets each corner's output vertex. */
PLOB_INTERNAL void pl_render_tris(const mesh *m, pl_arena *A, plob_tris *o, int *cmap);

#endif
