# Output

## The model

The result of a run is the state described in [model.md](model.md): the non-empty objects,
in creation order, each with its export flag and mesh:

- vertex positions;
- faces with their corners, material, flags (smooth 1, has-UV 2, weighted 4), tags and corner UVs;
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
both have the same mesh vertex, the same normal bits and the same UV bits (UVs are (0, 0) for
faces without UVs). Otherwise it gets a new output vertex. Triangles are listed face by face, in
the triangulation order above.

## Canonical serialization and hash

Two results are equal when their canonical serializations are. The **result hash** is the 64-bit
FNV-1a of that serialization (offset basis `0xcbf29ce484222325`, prime `0x100000001b3`), written
as 16 lowercase hex digits.

Encoding: `u32` is 4 bytes little-endian. `f64` is the 8 bytes of the binary64 value
little-endian, with −0 written as +0. `str` is a `u32` byte length followed by the bytes.

```
str  "plob3d-result"
str  version                          e.g. "0.1"
u32  object count (non-empty objects)
     per object, in creation order:
str  name
u32  exported (0 or 1)
u32  vertex count
     per vertex:  f64 x, f64 y, f64 z
u32  face count
     per face:    u32 corner count, then u32 vertex per corner
                  str material name
                  u32 flags
                  str tag name, for each tag the face has, in tag-table order
                  u32 0xFFFFFFFF
                  if has-UV: f64 u, f64 v per corner
u32  loose edge count
     per loose edge: u32 a, u32 b
u32  edge attribute count
     per entry, in (a, b) order: u32 a, u32 b, u32 flags
     (end of the object)
u32  texture count
     per texture: str name, str file ("" if none), u32 width, u32 height,
                  f64 tile u, f64 tile v, u32 baked, str space ("srgb" or "linear"),
                  u32 key (0xFFFFFFFF if none)
u32  material count
     per material: str name, u32 defined (0 or 1)
                   if defined: f64 color r, g, b, f64 metallic, f64 roughness,
                               f64 emit r, g, b, str texture name ("" if none),
                               str alpha ("opaque", "cutout" or "blend")
u32  marker count
     per marker:  str name, f64 at x, y, z, f64 dir x, y, z
u32  bake count
     per bake:    str texture, str map, str source object, str target object,
                  u32 owner count, u32 owner face per owner,
                  f64 sun x, y, z, f64 sunColor r, g, b, f64 sky r, g, b, f64 ground r, g, b,
                  f64 sunAngle, f64 aoDistance, u32 samples, u32 supersample,
                  f64 cage, f64 reach, u32 padding, u32 seed low 32 bits, u32 seed high
                  32 bits, u32 floor
```

The selection, the cursor, groups and diagnostics aren't part of the result. Neither is the
content of image files: the result covers their paths, and the **build hash**
([files.md](files.md)) adds their bytes.

## Exports (informative)

The reference CLI writes Wavefront OBJ and binary glTF. Both are converted to Y up with
(x, y, z) → (x, z, −y), and glTF positions and normals are stored as 32-bit floats. Markers
become named empty nodes in glTF. These conversions aren't part of the format.
