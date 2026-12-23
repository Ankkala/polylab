# Validation

After every step the mesh is checked. **Errors** stop the run at that step. **Warnings** are
reported at the step that introduced them. **Info** notes report things that are often fine,
like an open surface.

## Checks after every step

The checks run in this order. The second group runs only when the first found no error.

| severity | code | condition |
| --- | --- | --- |
| error | `degenerate` | a face with fewer than 3 corners, or with the same vertex at two corners |
| error | `zero-area` | a face (not degenerate) whose area is below 1e-12 m² |
| error | `duplicate-face` | two faces with the same set of vertices. The one with the higher index is reported. |
| error | `non-manifold-edge` | an edge used by more than two faces |
| error | `flipped` | an edge with two faces that both run it in the same direction, so one is wound backwards |
| warning | `non-planar` | a quad whose two triangulations both fold by more than 20°: with corners p0..p3, both `fold(p0, p1, p2, p3) > 20` and `fold(p1, p2, p3, p0) > 20`, where `fold(a, b, c, d)` is the angle (`acosd` of the clamped dot product) between the unit normals of triangles (a, b, c) and (a, c, d), or 0 if either triangle is degenerate. For more than 4 sides: some corner lies further than `0.01 * sqrt(area)` from the plane through the face center with the face normal. Faces with the *fan* flag aren't checked: how they are triangulated is given (`fan`), so their shape isn't in doubt. |
| warning | `bowtie` | a vertex used by two or more faces that aren't all connected to each other through edges at that vertex |
| warning | `coincident` | two vertices of the same island within 1e-6 of each other in every coordinate. The lower-indexed vertex of each pair is reported. |
| warning | `inverted` | a closed island (every one of its edges has exactly two faces) whose signed volume is negative. The signed volume sums, over its faces in ascending order and each face's fan triangles (p0, pk, pk+1), the value `dot(p0, cross(pk, pk+1))`. The island's lowest face is reported. |

## Final checks

These run once, after the last step, and only if every step succeeded:

| severity | code | condition |
| --- | --- | --- |
| warning | `wire` | each loose edge |
| warning | `loose-vert` | each vertex used by no edge |
| info, or warning with `expect closed: true` | `boundary` | each edge with exactly one face |
| warning | `budget` | the triangle count (Σ of corners − 2 over faces) exceeds `expect maxTris:` |
| warning | `self-intersection` | two triangles of the same island that share no vertex cross each other (below). All faces involved are listed. |
| warning | `clash` | for each pair in `expect apart: [['a', 'b'], ...]`: some face tagged `a` crosses some face tagged `b` (same test, any islands); or a tag in the pair was never used |

**Crossing triangles.** Faces are triangulated as in [output.md](output.md). Two triangles that
share no vertex *cross* when their interiors intersect, decided by Möller's interval test
(1997) in binary64. Plane distances with magnitude below 1e-10 count as 0. Coplanar pairs and
pairs whose intervals overlap by no more than 1e-10 (touching) don't count. Candidate pairs are
those whose axis-aligned bounding boxes overlap. The reference engine finds them by sweep and
prune, but the result is the same set however they are found.

## Reporting

- Issues are grouped by code, in the order the codes first occur. Each group becomes one
  diagnostic listing its elements (faces, vertices, or edges as vertex pairs) and a
  representative position.
- A warning is reported only for issues that weren't present after the previous step. An issue
  is identified by its code and the positions of its element's vertices, so a later step that
  doesn't touch an issue doesn't report it again.
- At the end, a warning whose issues are all gone is marked **transient** (resolved later), for
  example a hole opened and then bridged.
- `allow 'code', ...` turns later warnings with those codes into info.
- Diagnostics carry the step and source line of the operation that caused them. Final checks
  carry no line.
