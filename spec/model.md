# The model and how steps run

## State

Running a file builds up one or more **objects**, each a named **mesh**, plus a little state
around them.

**Objects** are numbered in order of creation. At the start there is one object, `main`, and
it is current. `object 'name'` makes another object current, creating it (empty or as a copy)
if needed (operations.md). Every operation works on the current object's mesh, selection and
groups. Each object keeps its own mesh and selection. The tables below, the cursor, the seed
and mirror editing are shared. An object has an *export* flag (true unless created with `export: false`)
that tells consumers whether it belongs in the exported model or is a helper such as a
high-poly bake source. Objects that end the run without vertices aren't part of the result,
except instances.

An object is a **mesh** or an **instance** (`instance`, operations.md): a model placed by
reference, with no mesh of its own. Every object has a **transform**, a 3x4 matrix
`M = [a b c t]` (rows x, y, z; a point p goes to `A·p + t`). A mesh's is the identity (its
vertices are in world space); an instance's places the model. Operations that edit geometry
fail on an instance (`instance`).

**Params** (`param name = value, range: [lo, hi]`): constants a file that imports or places this
one may give other values (`params:`). A param is a number, `true`/`false` or `[x, y, z]`,
written without names; given a value of the same kind by the referencing file, it takes it.
`range` tells tools the useful span. A params value the file doesn't have, or of another kind,
is an error of this file (`arguments`), which the referencing step reports.

**Vertices**: an array of positions (binary64 x, y, z).

**Faces**: an array. Each face is a list of corners, each corner a vertex index, counter-clockwise
seen from outside. A face also has:

- a **material**: an index into the material table;
- **flags**: *smooth* (shade smooth), *weighted* (smooth normals weighted by face area),
  *has-UV*, *has-color* and *fan* (the face is triangulated as the fan from its first corner,
  whatever its shape: [output.md](output.md), Triangulation);
- a set of **tags**: indices into the tag table;
- one UV pair (u, v) per corner, meaningful only while *has-UV* is set. UVs are normalized
  texture coordinates: u to the right, v **down**, (0, 0) at the image's top-left corner, so
  pixel x = u · width and y = v · height. Outside 0..1 the texture repeats.
- one **color** (r, g, b, a) per corner, linear, meaningful only while *has-color* is set (white,
  (1, 1, 1, 1), otherwise). Colors multiply the material's color (and texture), as glTF's
  `COLOR_0` does. A corner's color is its face's at that vertex: painting a vertex paints its
  corners on every face around it, painting a face paints all its corners (`paint`).

- UVs in further **UV layers** (UV maps): the file has a table of layer names, the first being
  `default` (the UVs above); `uv.layer` adds to it. A face has, per other layer k, a *has-UV(k)*
  bit and one UV pair per corner, meaningful while the bit is set.

**Corner attributes** are the UVs (of every layer) and the colors. They travel together: every rule in
[operations.md](operations.md) that keeps, copies, swaps, splits or clears a face's UVs (or its
*has-UV* flag) does the same with its colors (and *has-color*).

**Loose edges**: an array of vertex pairs `(a, b)` with `a < b`. These are edges that belong to no
face, such as a circle before it is filled.

**Edge attributes**: a map from unordered vertex pairs to flags: *sharp*, *seam*, *crease*. A pair
with no flags has no entry. Entries are kept sorted by `(a, b)`.

**Material table**: index 0 is `default`. A name gets the next index the first time an operation
refers to it (`material`, `material.define`). Each entry may carry a definition: color,
metallic, roughness, emission, a texture and an alpha mode; or a material file (path as written,
the params given with their values, and the file's tile, see `material.define`); and a UV
animation (`material.animate`).

**Texture table**: textures in order of declaration (`texture`). Each has a name, an optional
file path (kept as written, relative to the model file; running never reads it, see
[files.md](files.md)), a declared size in pixels (or none), a tile (meters per repeat, used by
world-space UV projections), a color space (`srgb` or `linear`), a transparent palette index (or
none) and a *baked* flag. A texture without a file is produced by a `bake` step of the file.

**Bakes**: in order of their steps. Each records a target texture, the source object, copies of
the target and source meshes as they were at the bake step, the owner faces, and the lighting
and sampling parameters ([bake.md](bake.md)).

**Tag table**: names, numbered in order of first use.

**Selection**: a kind (*face*, *edge* or *vert*) and a set of elements of that kind. Selected
edges are kept as vertex pairs. At the start the kind is *face* and the set is empty.

**Cursor**: a point, initially the origin. **Seed**: an integer, initially 0. **Mirror editing**:
off, or on across a plane `axis = at` (`symmetry`); initially off. It isn't part of the result.
**Expectations**:
`closed` (false) and `maxTris` (none). **Allowed codes**: warnings downgraded to info.
**Markers**: named points with an optional direction and properties, each belonging to the object that
was current when it was made. Names are unique per object.

**Groups**: named sets of elements that the most recent modeling operation exposes to
`select.last`, such as `sides` after `extrude`.

## Derived structure

Edges aren't stored. They are derived from the faces and loose edges whenever an operation needs
them, and always in this order:

1. **Edges** in order of first appearance: faces in ascending order, and within a face its corners
   in order, the edge running from corner *k* to corner *k+1* (the last corner closes to the
   first). Then loose edges in array order, skipping any already present. Each edge is the pair
   `(a, b)` with `a < b`.
2. **Edge → faces**: the faces using the edge, ascending, each once.
3. **Vertex → faces**: the faces using the vertex, ascending, each once.
4. **Vertex → edges**: the edges at the vertex, ascending by edge order.

**Newell vector** of a face with corner positions p0 … pn−1, summed in corner order with pn = p0:

```
nx = Σ (pi.y − pi+1.y) * (pi.z + pi+1.z)
ny = Σ (pi.z − pi+1.z) * (pi.x + pi+1.x)
nz = Σ (pi.x − pi+1.x) * (pi.y + pi+1.y)
```

The **face normal** is the Newell vector normalized: each component divided by
`sqrt(nx*nx + ny*ny + nz*nz)`, or the zero vector if that length is 0. The **area** is half that
length. The **center** is the corner positions summed in order, each component divided by the
corner count.

**Islands** are the connected parts of the mesh: vertices joined by edges (face edges or loose
edges). They are numbered in order of their lowest vertex.

## Selection, as faces, vertices and edges

Operations read the selection as whichever kind they work on:

| reading as | face kind | edge kind | vert kind |
| --- | --- | --- | --- |
| faces | the selected faces | faces all of whose edges are selected | faces all of whose corners are selected |
| vertices | corners of the selected faces | ends of the selected edges | the selected vertices |
| edges | edges of any selected face | the selected edges | edges whose both ends are selected |

Each reading lists elements in ascending order (edges in edge order).

## New and changed elements

- New vertices and faces are **appended**, in the order each operation specifies.
- A new face takes its attributes from a *template* face that the operation names: the material,
  the *smooth* and *weighted* flags, and the tags. It never takes UVs or colors. With no template it gets
  material `default`, flat shading and no tags.
- Changing a face's corner list clears its *has-UV*, *has-color* and *fan* flags, unless the
  operation says otherwise. An operation that keeps or copies a face's UVs does the same with its
  *fan* when the face it gives them to has all of the old one's corners, the first one first;
  otherwise *fan* is cleared (a piece of a split face, a face with a corner cut in).
- **Deletion** keeps the survivors in their relative order and renumbers them. Corner lists,
  loose edges, edge attributes and selected edges are remapped. Entries that refer to a deleted
  vertex are dropped.

## Running a step

Loading parses the file, evaluates every `let` and argument, and checks the types
([expressions.md](expressions.md)). Load errors stop everything. Otherwise the operation
statements are the **steps**, numbered from 1 in file order. Step *k* runs as follows:

1. **Groups** are cleared, unless the operation neither makes nor removes elements: a selection
   (`select.*`), a transform (`move`, `scale`, `rotate`, `align`, `snap`, `moveTo`, `drag`, `push`,
   `randomize`, `twist`, `taper`, `bend`), an attribute (`tag`, `untag`, `paint`, `smooth`, `flat`, `fan`, `markSharp`,
   `markSeam`, `crease`, every `material` and `uv` operation) or a setting (`symmetry`, `marker`,
   `cursorTo`, `cursorToSelected`, `texture`, `expect`, `allow`, `seed`). So `select.last` can read what an
   extrusion made after its top was scaled and its sides were mapped.
2. **The operation** runs ([operations.md](operations.md)). If it fails, the run stops with its
   error and the geometry is left as it was at the failure. Tools show the state after step
   *k − 1*.
3. **End of step**:
   - Corners are laid out again in face order. This changes no index.
   - Every vertex coordinate must be finite, or the run stops with the error `non-finite`.
   - Every coordinate and UV component equal to zero is set to +0, so there is no −0.
   - Edge attribute entries whose vertex pair is no longer an edge (of a face, or a loose edge)
     are removed, keeping the rest in order. Attributes live only as long as their edge.
4. **Validation** runs ([validation.md](validation.md)). An error stops the run at this step.

When every step has run without error, the final checks of [validation.md](validation.md) run on
every object (each non-empty object in order, the current one last). The resulting objects and
tables are the model ([output.md](output.md)).

An engine may also run only steps 1 … *n*, for tools that show the model step by step. The
result is exactly the state after step *n*, and the final checks don't run.
