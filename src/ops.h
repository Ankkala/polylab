/* Operation entry points and argument helpers shared by the ops_*.c files. */
#ifndef PLOB_OPS_H
#define PLOB_OPS_H

#include "internal.h"

/* Arguments of the running operation, by parameter name. */
PLOB_INTERNAL const value *opt(pl_ctx *c, const char *name);           /* NULL when not given */
PLOB_INTERNAL double opt_num(pl_ctx *c, const char *name, double dflt);
PLOB_INTERNAL int opt_int(pl_ctx *c, const char *name, int dflt);
PLOB_INTERNAL int opt_bool(pl_ctx *c, const char *name, int dflt);
PLOB_INTERNAL const char *opt_str(pl_ctx *c, const char *name, const char *dflt);
PLOB_INTERNAL v3 opt_vec3(pl_ctx *c, const char *name, v3 dflt);
/* A number or a vector: a number s gives (s, s, s) (or (s, s, 1) with flat2 for 2-vectors). */
PLOB_INTERNAL v3 opt_num_or_vec(pl_ctx *c, const char *name, v3 dflt);
PLOB_INTERNAL v3 opt_axes(pl_ctx *c, const char *what, const char *name, double none);
PLOB_INTERNAL m3 pl_rotation(pl_ctx *c); /* rotate's, by axis and degrees or by x:, y:, z: */

/* Shared helpers */
PLOB_INTERNAL pl_eval pl_run_eval(pl_ctx *c, jmp_buf *jb, char *errbuf);
PLOB_INTERNAL void pl_eval_failed(pl_ctx *c, pl_eval *E) PL_NORETURN;
PLOB_INTERNAL ivec need_faces(pl_ctx *c, const char *what);  /* selected faces, error if none */
/* The faces fs each start at their corner start[i] (NULL: as they do) and are fans from it (on), or
 * stop being fans; with mirror editing, their mirror faces do the same. */
PLOB_INTERNAL void pl_run_where(pl_ctx *c, int kind, uint8_t *cand, int n, const double *uv);
PLOB_INTERNAL ivec pl_near_each(pl_ctx *c, const char *op, int kind, const ivec *el, const value *pts, ivec *of);
PLOB_INTERNAL ivec pl_verts_near(pl_ctx *c, const char *op, const value *pts, ivec *of);
PLOB_INTERNAL void check_each(pl_ctx *c, const char *op, const value *each, int n, const char *values, const char *elems);
PLOB_INTERNAL void set_fans(pl_ctx *c, const ivec *fs, const int *start, int on);
PLOB_INTERNAL ivec pl_all_faces(pl_ctx *c);
PLOB_INTERNAL ivec need_verts(pl_ctx *c, const char *what);
PLOB_INTERNAL double point_seg_dist2(v3 p, v3 a, v3 b);         /* squared distances (spec/operations.md 2.18) */
PLOB_INTERNAL double point_tri_dist2(v3 p, v3 a, v3 b, v3 c);
PLOB_INTERNAL double point_face_dist2(pl_ctx *c, v3 p, int f);
PLOB_INTERNAL v3 sel_pivot_point(pl_ctx *c, const char *pivot, const int *verts, int n);
PLOB_INTERNAL void place_new(pl_ctx *c, int v0, int f0, int w0); /* apply at/rotate/tag to new geometry */
PLOB_INTERNAL void select_new_faces(pl_ctx *c, int f0);
PLOB_INTERNAL int vert_islands(pl_ctx *c, int **island_of);     /* connected parts by vertices */

PLOB_INTERNAL void op_expect(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_allow(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_seed(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_symmetry(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_marker(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_cursor_to(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_cursor_to_selected(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_plane(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_face(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_faces(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_loft(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_grid(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_cube(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_cylinder(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_cone(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_circle(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_uvsphere(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_quadsphere(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_add_torus(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_all(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_none(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_invert(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_faces(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_edges(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_verts(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_tagged(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_last(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_linked(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_grow(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_shrink(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_boundary(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_loop(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_ring(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_select_mode(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_move(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_scale(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_rotate(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_align(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_snap(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_move_to(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_drag(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_push(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_randomize(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_extrude(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_inset(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_loop_cut(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_subdivide(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_bevel(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_bridge(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_fill(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_grid_fill(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_delete(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_dissolve(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_merge(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_collapse(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_weld(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_bisect(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_duplicate(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_split(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_flip(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_triangulate(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_knife(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_connect(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_rotate_edge(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_paint(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_flipbook(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_layer(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_poke(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_circularize(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_spin(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_mirror(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_symmetrize(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_array(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_solidify(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_subsurf(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_twist(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_taper(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_bend(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_material(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_material_define(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_material_import(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_material_animate(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_tag(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_untag(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_smooth(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_flat(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_fan(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_mark_sharp(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_mark_seam(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_crease(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_box(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_planar(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_cylinder(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_move(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_scale(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_rotate(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_object(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_instance(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_texture(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_set(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_corners(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_reset(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_snap(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_fit(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_unwrap(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_pack(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_uv_mirror(pl_ctx *c, const value *a, const uint8_t *g);
PLOB_INTERNAL void op_bake(pl_ctx *c, const value *a, const uint8_t *g);

#endif
