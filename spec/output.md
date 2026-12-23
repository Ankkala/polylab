# Output

## The model

The result of a run is the state described in [model.md](model.md): the non-empty objects,
in creation order, each with its export flag and mesh:

- vertex positions;
- faces with their corners, material, flags (smooth 1, has-UV 2, weighted 4, has-color 8, fan 16), tags,
  corner UVs and corner colors;
- loose edges;
- edge attributes (sharp 1, seam 2, crease 4);
- the material table with definitions;
- the texture table;
- the tag table;
- markers;
- bakes (the textures they produce are computed by [bake.md](bake.md)).

This is the polygon mesh as modeled. Consumers that need triangles and shading normals derive
them as below. The derivation is part of the format, so every consumer gets the same triangles.

## Triangulation

Each face splits into triangles of its own corners, given as corner indices within the face:

- **3 corners**: (0, 1, 2).
- **A *fan* face** (4 or more corners, the flag *fan* set by `fan`, `uv.set` or `uv.reset`): the fan
  from its first corner, (0, j, j + 1) for j = 1 … n − 2, whatever its shape. This is the hidden
  diagonal of a quad that modeling programs let one turn, and how renderers that draw polygons as
  fans cut them.
- **4 corners**: project the face to 2D (below), and let `ck` be the 2D cross product at corner
  k, `cross(p(k−1), pk, p(k+1))`, where `cross(a, b, c) = (b.x − a.x) * (c.y − a.y) − (b.y − a.y) * (c.x − a.x)`.
  - If `c0 <= 0` or `c2 <= 0`, split along 0–2: (0, 1, 2), (0, 2, 3).
  - Otherwise, if `c1 <= 0` or `c3 <= 0`, split along 1–3: (0, 1, 3), (1, 2, 3).
  - Otherwise split along the shorter diagonal in 3D, comparing squared lengths, with 0–2
    winning ties.
- **More corners**: ear clipping in 2D. Keep the remaining corners in a list, starting with all
  of them and a scan position *i* = 0. Repeat while more than three remain:
  1. Scan t = 0, 1, … over the corners starting at position *i*. Corner *c* at position
     (i + t) mod r, with previous corner *a* and next corner *b*, is an **ear** when
     `cross(a, c, b) > 0` and no other remaining corner lies inside or on the triangle (a, c, b).
     Corners whose 2D position equals a, c or b are ignored in that test. "Inside or on" means
     `cross(a, c, p) >= 0`, `cross(c, b, p) >= 0` and `cross(b, a, p) >= 0`.
  2. Clip the first ear found: emit (a, c, b) and remove c. If no corner is an ear, clip the
     corner at position *i* mod r.
  3. Continue scanning from the position the clipped corner had, modulo the new count.

  Then emit the last three corners.

**Projection**: let (nx, ny, nz) be the face's Newell vector. Drop the *dominant axis*: z if
|nz| ≥ |nx| and |nz| ≥ |ny|, else y if |ny| ≥ |nx|, else x. Ties favor z, then y. The same rule
picks the dominant axis wherever an operation needs one. Let s = −1 if the dropped component is
negative, else 1. The 2D point is (y, z·s) when x is dropped, (z, x·s) when y is dropped, and
(x, y·s) when z is dropped.

## Shading normals

Every face corner gets a normal:

- **Flat face**: the face normal.
- **Smooth face**: find the *smooth fan* of the corner's vertex v. Start from the face, and
  repeatedly cross the face's two edges at v to the faces on their other side, but only across an
  edge that has exactly two faces, both smooth, and isn't marked sharp. Take the fan's faces in
  ascending order and sum `normal(g) * w(g)`, where w is the face's corner angle at v in degrees
  (`acosd` of the clamped dot product of the unit vectors to the previous and next corner). If
  the corner's own face is *weighted*, w is instead the face area. The corner normal is that sum
  normalized, or the face normal when the sum is zero.

## Render-ready triangles

`plob_result_tris` (in the reference library) produces indexed triangles. Corners are visited in
face order and corner order. A corner shares an output vertex with an earlier corner exactly when
both have the same mesh vertex, the same normal bits, the same UV bits (UVs are (0, 0) for faces
without UVs), the same UV handedness, the same color bits (white, (1, 1, 1, 1), for faces
without colors) and, for every other UV layer, the same UV bits there ((0, 0) where the face has
none). Each output vertex has its corner's color. Otherwise it gets a new output vertex. Triangles are
listed face by face, in the triangulation order above.

A face's **UV handedness** is the sign of `Σ (u_k·v_{k+1} − u_{k+1}·v_k)` over its corners k (the
next of the last is the first), summed in corner order: 1, −1, or 0 for a face without UVs or with
zero UV area. Mirrored UVs have the other sign, so the two halves of a mirrored layout don't
share vertices at the seam even where their UVs meet.

## Tangents

Every output vertex gets a **tangent** for normal maps: a unit vector t along increasing u,
perpendicular to the vertex normal n, and a sign w (1 or −1) such that `w · cross(n, t)` points up
the image (decreasing v). This is glTF's `TANGENT` attribute, and the frame bakes write normal
maps in ([bake.md](bake.md)). Material normal maps use the same convention: +x along u, +y up the
image ([materials.md](materials.md)).

1. Every vertex starts with T = (0, 0, 0) and B = (0, 0, 0).
2. For each triangle in order whose face has UVs, with corners p0, p1, p2 and UVs (u_i, v_i):
   `e1 = p1 − p0`, `e2 = p2 − p0`, `du1 = u1 − u0`, `dv1 = v1 − v0`, `du2 = u2 − u0`,
   `dv2 = v2 − v0`, `r = du1·dv2 − du2·dv1`. If r is 0, skip the triangle. Otherwise
   `su = (e1·dv2 − e2·dv1) / r` and `sv = (e2·du1 − e1·du2) / r` (component by component), and
   `area = |cross(e1, e2)| / 2`. If |su| or |sv| is 0, skip it. Else add `su / |su| · area` to the
   T and `−sv / |sv| · area` to the B of its three vertices, in triangle order.
3. Per vertex: `t = T − n·(n·T)`. If `|t| > 1e-12`, the tangent is `t / |t|`, and w is −1 when
   `cross(n, t/|t|)·B < 0`, else 1. Otherwise (no UVs, or none giving a direction) take a =
   (1, 0, 0), or (0, 1, 0) when `|n.x| > 0.9`; the tangent is `a − n·(n·a)` normalized, w = 1.

`|x|` is `sqrt(x·x + y·y + z·z)`, dot products sum x, y, z in that order, and cross products are
`(a.y·b.z − a.z·b.y, a.z·b.x − a.x·b.z, a.x·b.y − a.y·b.x)`. Tangents aren't part of the hash.

## Canonical serialization and hash

Two results are equal when their canonical serializations are. The **result hash** is the 64-bit
FNV-1a of that serialization (offset basis `0xcbf29ce484222325`, prime `0x100000001b3`), written
as 16 lowercase hex digits.

Encoding: `u32` is 4 bytes little-endian. `f64` is the 8 bytes of the binary64 value
little-endian, with −0 written as +0. `str` is a `u32` byte length followed by the bytes.

```
str  "plob3d-result"
str  version                          e.g. "0.1"
u32  object count (non-empty objects and instances)
     per object, in creation order:
str  name
u32  exported (0 or 1)
u32  kind (0 mesh, 1 instance)
f64  transform, 12 entries row by row
     an instance: str path as written, u32 param count, then per param given (in strcmp order
                  of names): str name, u32 components (1 or 3), f64 per component (true 1,
                  false 0); and nothing more for this object
u32  vertex count
     per vertex:  f64 x, f64 y, f64 z
u32  face count
     per face:    u32 corner count, then u32 vertex per corner
                  str material name
                  u32 flags
                  str tag name, for each tag the face has, in tag-table order
                  u32 0xFFFFFFFF
                  if has-UV: f64 u, f64 v per corner
                  if has-color: f64 r, f64 g, f64 b, f64 a per corner
                  if it has UVs in other layers: u32 the layer bits (bit k for layer k),
                    then per such layer k ascending: str layer name, f64 u, f64 v per corner
u32  loose edge count
     per loose edge: u32 a, u32 b
u32  edge attribute count
     per entry, in (a, b) order: u32 a, u32 b, u32 flags
     (end of the object)
u32  texture count
     per texture: str name, str file ("" if none), u32 width, u32 height,
                  f64 tile u, f64 tile v, u32 baked, str space ("srgb" or "linear"),
                  u32 key (0xFFFFFFFF if none), str origin (the import that brought it, as
                  written in this file; "" for this file's own)
u32  material count
     per material: str name, u32 defined (0 or 1)
                   if defined: f64 color r, g, b, f64 metallic, f64 roughness,
                               f64 emit r, g, b, str texture name ("" if none),
                               str alpha ("opaque", "cutout", "blend" or "add"),
                               u32 animation (0 none, 1 scroll, 2 frames)
                               if scroll: f64 a, f64 b (UV units per second)
                               if frames: u32 count, then per frame: f64 duration,
                                          f64 a, b, c, d, e, f (UV units), str texture
                                          name ("" if none), str UV layer name
                               str material file as written ("" if none)
                               if a file: str origin (as for textures),
                                          u32 param count, then per param given, in
                                          strcmp order of names: str name,
                                          u32 components (1 or 3), f64 per component
                                          (true 1, false 0)
u32  marker count
     per marker:  str name, str object name, f64 at x, y, z, f64 dir x, y, z
u32  bake count
     per bake:    str texture, str map, str source object, str target object,
                  u32 owner count, u32 owner face per owner,
                  f64 sun x, y, z, f64 sunColor r, g, b, f64 sky r, g, b, f64 ground r, g, b,
                  f64 sunAngle, f64 aoDistance, u32 samples, u32 supersample,
                  f64 cage, f64 reach, u32 padding, u32 seed low 32 bits, u32 seed high
                  32 bits, u32 floor, f64 range lo, f64 range hi
     then, per marker that has properties: u32 marker index, value (the record)
```

A `value` is a u32 kind, then: 1, a number: f64; 2, a boolean: u32 (0 or 1); 3, a string: str; 4, a
list: u32 count, then its values; 5, a record: u32 count, then per entry, in strcmp order of the
names: str name, value.

The selection, the cursor, groups and diagnostics aren't part of the result. Neither is the
content of image and material files: the result covers their paths (and a material's params),
and the **build hash** ([files.md](files.md)) adds their content. What a material file's header
does to the model (its tile, in world-space UVs) is in the result like any other geometry.

## Exports (informative)

The reference CLI writes Wavefront OBJ and binary glTF. Both are converted to Y up with
(x, y, z) → (x, z, −y), and glTF positions and normals are stored as 32-bit floats. Markers
become named empty nodes in glTF, their properties the node's `extras`. These conversions aren't part of the format.
