# Design: a text language for materials

Status: **in progress.** The language core and models using materials (steps 3 and 4 of the
plan) are built and specified: [spec/materials.md](../../spec/materials.md), and in
spec/operations.md (`material.define ..., from:`), output.md (tangents), bake.md (material
files in bakes) and files.md. The spec is normative where the two differ. Built differently from
this proposal: `warp` takes `dx:` and `dy:` (two gray fields) rather than `by:`; bricks have an
`offset:` (0.5 running bond, 0 stack bond) but no Flemish bond yet; `image` has no `size:` yet;
raster reads inside a material are bilinear, without mip filtering (bakes filter); bakes evaluate
materials at their reference texel only (no `materialTexel:`), read owners' material files only
for their plain values, and the one-bounce light reads materials unfiltered. `plob render` and
Studio draw a material's base color times AO; normal mapping is in `plob mat render` only. The rest of this document is still
a proposal. When a part is built, its rules move into `spec/` and the reasons into `DESIGN.md`. File references
(models using materials, materials using images and other materials) are designed in
[references.md](references.md).

## Why

Models are text in source control: diffable, reviewable, writable by people and agents alike.
Materials should be too. A tiling PBR material (base color, normal, roughness, metallic, ambient
occlusion, height) is today usually a set of 4K images exported from a node graph in Substance
Designer, or downloaded. The images are large binary blobs, and the graph that made them is a
binary file in another program. polylab v1's sister project, materialab, showed that materials
written as code work well: procedural generators in GLSL, previewed from many viewpoints at once,
exported as texture sets for Godot and glTF. This is its successor, designed from scratch:

- **A text graph, not shaders.** A material is a graph of image operations, like a Substance
  Designer graph, written as text: each `let` is a node, each reference to it a wire, and
  `output` names the channels. No GPU code, no loops.
- **The language of models.** The same syntax, expressions, `let`, lambdas, named arguments and
  numerics, with the extensions listed below. One parser, one set of habits.
- **Deterministic.** The same file gives the same pixels on every machine, like geometry. The
  library evaluates materials, and the conformance suite pins hashes of their images.
- **Real-world scale.** A material declares the size of its tile in meters, and every size in
  it (brick length, blur radius, bump depth) is in meters, so it lines up with the models' world
  UVs (`uv.box` with a tile) and looks right at any resolution.

## An example

```
plobmat 0.1
# Red brick, running bond. One tile is 2 m x 1.2 m: 8 bricks across, 16 courses high.
graph 'red_brick', tile: [2, 1.2], texel: 0.001, height: [-0.006, 0.012]
param age = 0.3, range: [0, 1]                     # grime; models can override it
param seed = 1

let b      = pattern.bricks(columns: 8, rows: 16, offset: 0.5, mortar: 0.01, bevel: 0.004, seed: seed)
let tone   = gradient(random(b.id, seed: seed + 1), [rgb('#6b2d22'), rgb('#9b4a36'), rgb('#7a3426')])
let speck  = noise.cells(size: 0.004, seed: seed + 2)
let face   = tone * (0.9 + 0.2 * speck)
let mortar = rgb('#8a8478') * (0.85 + 0.3 * noise.value(size: 0.01, seed: seed + 3))
let grime  = levels(noise.fbm(size: 0.4, octaves: 5, seed: seed + 4), lo: 0.45, hi: 0.8) * age
let chips  = levels(noise.cells(size: 0.03, seed: seed + 5), lo: 0.92, hi: 0.95) * b.edge
let height = b.height * 0.012 - chips * 0.004 + speck * 0.0005          # meters

output baseColor: mix(mix(face, mortar, b.mortar), rgb('#3b3a33'), grime * 0.6),
       height: height,
       normal: normal.fromHeight(height),
       roughness: mix(0.82, 0.95, b.mortar) - grime * 0.1,
       ao: ao.fromHeight(height, radius: 0.02)
```

Seeds are explicit arguments, derived from one `param seed`, so a diff shows exactly which
generator changed. `plob check` warns when two generators of the same kind share a seed.

## The model

**Values.** Besides numbers, vectors, strings and records, a material has **fields**: values that
vary over the tile, like images without a resolution. A field is *gray* (one channel), *color*
(three), or *vector* (two, for warps and flow). Types, including a field's kind (below), are
checked at load time, so a wrong wire fails before anything is computed.

**Nodes** are functions that return fields: `noise.fbm(size: 0.4, octaves: 5)`. Some return
several fields as a record: `pattern.bricks` gives `height`, `mortar`, `edge`, `id` and `local`
(coordinates within each brick), read as `b.height`.

**The tile.** A field is defined over the tile, `0 <= x < W`, `0 <= y < H` meters (x right, y
down, like UVs), and repeats across its edges. Every node keeps that seamless:

- Generators fit a **whole number of cells** into the tile on each axis: a requested size `s`
  becomes `W / max(1, round(W / s))` along x, and likewise along y. When the tile isn't a
  multiple of the size, cells stretch a little along one axis (0.5 m cells on a 1.2 m axis become
  0.6 m), so choose sizes that divide the tile.
- Raster nodes wrap around the tile edges.

**Two kinds of fields.** The kind is part of the type, because it decides how a field is sampled.

- **Continuous** fields are functions of position: noises, patterns, gradients, the coordinate
  fields, and arithmetic on continuous fields. They can be evaluated exactly at any point.
- **Raster** fields come from nodes that need neighbors: blur, normal and AO from height, distance,
  slope blur, edges, flood fill (one random value per enclosed region, as Substance does),
  curvature, images. They exist on the evaluation grid, and anything derived from a raster field
  is raster.
- Reading a field at other positions (`warp`, `transform`, `sample`) evaluates a continuous input
  exactly there, recomputing its whole chain at the new positions (a cost to know about), and a
  raster input by filtered lookup: bilinear when magnifying, from a mip pyramid when minifying, so
  `tile(f, 8)` of a raster field doesn't alias.
- `plob check` and `--node` show each node's kind.

**The evaluation grid.** A material is evaluated on a grid of texels, at their centers. The grid
for a resolution of w x h has texels of size `W/w` by `H/h`, so **texels are generally not
square**: the 2 x 1.2 m tile at 2048 x 2048 has 0.98 x 0.59 mm texels, and square texels can't
fit at all (1228.8 rows). Every raster node is specified for `dx != dy` and fractional radii from
the start, and the conformance suite pins a non-square tile.

- `texel:` in the header declares the material's **reference texel size** (meters). Its grid is
  `max(1, round(W / texel))` by `max(1, round(H / texel))`. Bakes and the conformance suite use it,
  so their pixels come from the file alone (see Bakes).
- Exports and previews may evaluate at any other resolution. Different resolutions give different
  images of the same material, converging as resolution grows; each is deterministic.

**Escape hatch**: the **coordinate fields** `pos.x` and `pos.y` (meters) and per-texel arithmetic
and built-ins on fields express anything a per-texel formula would (`sind(pos.x / 0.2 * 360)`), and
`sample(f, x, y)` reads a field at other positions given as fields (filtered as above for raster
fields). This replaces materialab's hand-written GLSL for anything the node set doesn't cover.
(A per-texel lambda, `field(p => ...)`, was dropped after measuring: the language's evaluator
costs about 1.2 µs a call, 20 s per node at 4K on one thread, while field arithmetic is a plain
loop per operation.)

**Statements** of a material file: the version line, `graph name, tile:, texel:, height:`
(first), `param`, `let`, and one `output`. (`graph`, not `material`: in a model,
`material 'x'` assigns a material to faces, and agents write both kinds of file.) There are no
steps and nothing changes in place, so order only matters for reading: a name must be defined
before it is used, which also rules out cycles. `tile:`, `texel:` and `height:` are numbers, not
expressions of parameters, so a model can read the header without evaluating the graph.

### Language changes

The model language needs these extensions, to be scoped in `spec/syntax.md` and
`spec/expressions.md`:

1. **Named arguments in calls**: `noise.fbm(size: 0.4)`. Today built-in functions take positional
   arguments only.
2. **Dotted function names** (`noise.fbm`), as operation names already are.
3. **Statements** for material files: `graph`, `param name = value, range:` (also used by models,
   [references.md](references.md)), `output`.
4. **Field values**, with `+ - * /`, unary `-`, and the numeric built-ins (`min`, `max`, `clamp`,
   `lerp`, `abs`, `floor`, ...) applied texel by texel. Mixed operands broadcast: a number or a
   3-list with a gray field gives a gray or a color field; gray with color gives color.
5. **Comparisons** on fields give gray fields of 0 and 1. `and`, `or` and `not` are not defined on
   fields (they short-circuit on numbers); use `min`, `max` and `1 - x` for masks.
6. **Colors**: `rgb('#9b4a36')` converts an sRGB hex color to linear; a 3-list is a linear color.
7. **Coordinate fields** `pos.x`, `pos.y`, and `sample(f, x, y)` with field arguments.

## Nodes

The first 25 (marked **bold**) are enough for brick, concrete and planks and are built first; the
rest follow as the test set needs them.

| group | nodes |
| --- | --- |
| noise | **`noise.value`**, **`noise.perlin`**, **`noise.fbm`**, **`noise.cells`** (Worley: distance, edge, id), `noise.ridged`, **`noise.white`** |
| patterns | **`pattern.bricks`** (running, stack, Flemish bonds), **`pattern.tiles`**, **`pattern.planks`** (with random lengths), `pattern.hexes`, `pattern.scatter` (shapes placed at random, non-overlapping), `pattern.lines`, **`pattern.gradient`** |
| shapes | `shape.disc`, `shape.box`, `shape.bevel` (profiles for patterns and scatter) |
| adjust | **`levels`**, **`curve`** (points), **`gradient`** (gray to color), **`invert`**, `quantize`, `hsl` |
| combine | **`mix(a, b, t)`**, **`blend(a, b, mode:)`** (multiply, screen, overlay, height-max ...), `select` |
| space | **`warp(f, by:, amount:)`**, **`transform`**, **`tile`**, `mirror` |
| raster | **`blur`**, `sharpen`, `slopeBlur`, `distance`, `edges`, `floodFill`, `curvature` |
| conversions | **`normal.fromHeight`**, **`ao.fromHeight`**, `height.fromNormal` |
| random | **`random(id, seed:)`** (a value per id, for per-brick or per-plank variation) |
| inputs | **`image(path, space:)`**, `material(path, params:)`, `blend.materials(a, b, mask:, height:)` |
| escape | **`pos.x`**, **`pos.y`** (coordinate fields), **`sample(f, x, y)`** |

**Keeping the tile.** `transform` may offset freely, rotate by 180 degrees (by 90 or 270 only on a
square tile) and scale by whole numbers; `tile` repeats a whole number of times. Anything else
would break the repeat, so it is an error.

**Images** (`image('scans/rock_height.png', space: 'linear')`) map onto the whole tile by default
(`size: [w, h]` in meters to repeat it within the tile, a whole number of times). They are raster
fields at the image's own resolution, filtered like any raster field when the grid differs. The
color space is declared, never read from the file ([references.md](references.md), Images).

**Materials inside materials.** `material(path, params:)` gives another material's channels, and
`blend.materials(a, b, mask:, height:)` mixes two materials channel by channel, optionally
height-aware (moss settles in mortar joints), the way Substance blends materials. This is how one
brick graph and one moss graph give clean, grimy and mossy variants without copying. A material
used inside another must repeat with it: the outer tile must be a whole multiple of the inner one
on each axis (a 1 x 1 m moss inside a 2 x 1.2 m brick isn't, so that is an error), unless
`fit: true` rescales it, explicitly giving up its real-world scale.

## Outputs

| channel | in the graph | written as | default |
| --- | --- | --- | --- |
| `baseColor` | linear color | sRGB, 8 or 16 bit | 0.8 gray |
| `normal` | tangent-space unit vector | OpenGL convention (green up, as glTF) | from `height` if given, else flat |
| `height` | meters, + out of the surface | 16 bit over the range the header declares (`height: [lo, hi]`); values outside it are clamped, with a warning | 0 |
| `roughness`, `metallic`, `ao` | 0..1 | linear, 8 bit | 0.5, 0, 1 |
| `emission` | linear color | linear | black |
| `opacity` | 0..1 | linear (cutout or blend is the model's choice) | 1 |
| `clearcoat`, `clearcoatRoughness` | 0..1 | linear | absent |
| `anisotropy` | strength 0..1 and a direction (vector field) | as glTF `KHR_materials_anisotropy` | absent |

The height range is declared, not measured, because a measured range would change with the
resolution. Clearcoat and anisotropy are there because materialab's lacquered woods and brushed
metals, part of the test set, use them; glTF has extensions and Godot has parameters for both.
Packing channels for an engine (ORM: occlusion, roughness, metallic in one image) is an export
choice, not part of the material.

## Parameters

`param name = value, range: [lo, hi]` exposes a value: a number, color, seed or switch. Tools show
parameters as sliders. Models override them per use:

```
material.define 'brick_old', from: 'materials/red_brick.plobmat', params: { age: 0.8, seed: 4 }
```

A material with different parameters is a different asset for caching and hashing.

## Models using materials

```
material.define 'brick', from: 'materials/red_brick.plobmat'
select.faces tag: 'walls'
material 'brick'
uv.box                     # world scale: the material's 2 m x 1.2 m tile sets the repeat
```

- `material.define ..., from:` resolves the material file and reads its header at that step, and
  fails there if it can't ([references.md](references.md)). The material's tile replaces a
  texture's `tile:` for world-space projections.
- The result's material records the reference (path, parameters). Consumers ask the library for
  the channel images at the resolution they want; the library evaluates and caches them.
- Renders, exports and Studio show the evaluated maps; exports write them as PNG sets (and Godot
  or glTF material definitions).

### Bakes

Bakes sample the high-poly object's materials. Bake pixels are the same for every consumer, so
everything a bake reads must come from the files:

- **Resolution**: a bake evaluates each material at its declared reference texel size (`texel:`),
  or at a size the bake step sets (`materialTexel:`), which is recorded and hashed. Never at a size
  a consumer picks.
- **Filtered lookups.** Baking a 2 m brick tile at 1 mm texels onto a wall texture at 1 cm texels
  must average, not pick single texels, or it aliases into noise. The library builds a mip pyramid
  of each evaluated map (a specified 2 x 2 box filter, respecting the tile's repeat) and samples
  it at the level the bake texel's footprint on the high poly calls for.
- **More maps**: `bake map:` gains `roughness`, `metallic`, `height`, `emission` and `opacity`, so a
  low-poly atlas gets every channel of the high poly's materials, not just color and normals.
- **Tangents.** The library defines deterministic per-vertex tangents (smooth across a UV island,
  specified), returns them from `plob_result_tris`, writes them as glTF `TANGENT`, and bakes normal
  maps in that frame. Engines use supplied tangents, so matching MikkTSpace bit for bit isn't
  needed. This replaces the per-triangle frame `bake.md` uses today, which doesn't match
  interpolated tangents on curved islands, and it is decided before bakes sample material normals.
  It changes the pixels of normal bakes, a format change made on purpose.

## Determinism and performance

- **Every field-valued operation rounds its result to binary32, texel by texel**: each operator
  and each call, not each `let`. So naming a subexpression or inlining a `let` never changes a
  pixel, and any evaluation strategy (node by node, fused, row bands, threads) gives identical
  results. Field arithmetic is then plain IEEE binary32: `+ - * /` and `sqrt` computed in binary64
  and rounded to binary32 equal the binary32 operation on binary32 operands (binary64 has more than
  2 x 24 + 2 bits, so the double rounding is harmless), which allows float SIMD.
- Inside a built-in node, arithmetic is binary64 with the
  elementary functions of `spec/numerics.md`, rounded once at the result. Noises use specified
  integer hashing.
- binary32 is enough: a height of a few centimeters in meters resolves to about 1e-9 m. Ids (per
  brick, per region) are exact up to 2^24.
- A 4K gray field is 64 MB, a color field 192 MB. Fields are freed after their last use, and
  continuous chains are evaluated in row bands without storing whole images, but the brick example
  at 4K still holds several full fields at its widest point: around a gigabyte. 2K is a quarter of
  that.
- **Measured** (prototype, Apple M-series, 4096 x 4096, binary64 inside, binary32 stored): running
  bricks + 5-octave gradient-noise fBm + Worley cells in one pass, 0.13 s on 16 threads (1.5 s on
  one); normal from height 0.007 s; AO from height (8 directions, doubling steps) 0.16 s. The
  x86-64 build gives bit-identical fields. So the precision rules stand, and a few dozen nodes at
  4K take seconds.
- Tools cache evaluated nodes by content (the node and its inputs), so changing a late node
  re-evaluates only what depends on it.
- A GPU preview is possible for interactive sliders in Studio, but it isn't normative: the images
  that count come from the library.

### The evaluation API

The library is libc-only and starts no threads; the host drives parallelism, as with bakes
(`plob_bake_rows`). Evaluation is a sequence of **stages**, because a raster node needs its whole
input before it starts:

```c
plob_mat_eval *e = plob_mat_begin(material, params, w, h, channels, err, errlen);
for (int s = 0; s < plob_mat_stage_count(e); s++) {
    if (plob_mat_stage_parallel(e, s))
        /* rows split over the host's threads, in any order */
        plob_mat_rows(e, s, y0, y1);
    else
        plob_mat_rows(e, s, 0, h);    /* floodFill, distance: whole-image algorithms */
}
plob_mat_end(e, images);              /* the requested channels, 8 or 16 bit, or binary32 */
plob_mat_peak_bytes(e);               /* known after begin, before any work */
```

Allocation goes through the library's allocation hook, so a host can cap memory.

## Versions

Material files carry their own version line, `plobmat 0.1`, separate from models' `plob3d`. A fix
to a noise then doesn't change the version every model declares, and the two can freeze at 1.0
independently. Each `plobmat` version names the `plob3d` version whose syntax and numerics it
builds on. Engines state **profiles**: *geometry* (running models), *bakes*, *materials*. A game
that runs `.plob` files at load time for geometry implements the geometry profile and doesn't carry
a material evaluator.

## Tools

- `plob mat render FILE` (built, tools/matview.c) writes a contact sheet for agents and reviewers, after materialab's nine
  views: a lit cube, a sphere under sun and sky, a 2 x 2 tiled flat view (seams and repetition),
  raking light at close range (relief), a grazing view to the horizon (mips and gloss), and the raw
  maps. `--node NAME` shows any intermediate node, the way `plob render --at` shows any step.
- **The renderer needs work for this.** `tools/render.c` shades diffuse only and ignores roughness
  and metallic. The sheet needs normal mapping, specular (GGX) and an environment (sun and sky), or
  agents can't judge two of the channels. That is part of the materials milestone, not extra.
- `plob mat export FILE -r 2048 [--pack orm] [-o DIR]` writes the maps (to `out/` by default).
- `plob check` checks material files too, and shows node kinds.
- Studio gets a material view: the previews, the parameters as sliders that edit the text, and a
  preview of the node under the cursor. A visual node editor can come later, on the same text,
  with nodes laid out automatically: positions stay out of the file, which would otherwise make
  comments meaningful or clutter the graph.

## What carries over from materialab

The nine-view preview, real-world tile sizes, parameters with sliders, and Godot and glTF export.
Its materials (brick, wood, concrete, marble, slate, metals) become the test set: rebuilding them
shows whether the node set is complete. What changes: GLSL and the GPU give way to a text graph and
a deterministic CPU reference; TypeScript in the browser gives way to the C library.

## Plan

1. **References foundation** ([references.md](references.md)): resolve and fetch, ids, path rules,
   the library's PNG decoder (16 bit, interlaced), dependency listing, diagnostics with files. File
   textures move onto it.
2. **Prototype and measure** (done): fBm, bricks, cells, normal and AO at 4K; the precision rules
   stand, and per-texel lambdas gave way to coordinate fields.
3. **The material language core** (built): the language changes, fields and kinds, the staged evaluator,
   the first 25 nodes, outputs and parameters, `spec/materials.md`, conformance hashes (including a
   non-square tile). The renderer's normal mapping, GGX and environment; `plob mat render` and
   `export`. Rebuild materialab's red brick and concrete.
4. **Models use materials** (built): `material.define ... from:`, world UVs from the material's tile,
   renders and exports with the maps. Per-vertex tangents; bakes that sample graph materials, with
   filtering and the new maps.
5. **Imports and instances** of models, object transforms, markers per object
   ([references.md](references.md)).
6. **Studio** (built, for viewing): the file's code beside the contact sheet, any node by
   selecting its line, params to try (not saved), and lighting controls (time of day, overcast,
   exposure, light angle); following the file on disk. Editing in Studio, and a node editor, come
   with its redesign.

## Decided after review

- Node positions stay out of the text; a node editor lays the graph out itself.
- Tangents: our own deterministic per-vertex tangents, exported and baked in (above).
- binary32 is enough between operations; ids are exact up to 2^24.
- One material per file.
- Resolution: a material declares a reference texel size, used by bakes and conformance; exports
  choose their own.
- Seeds are explicit arguments; there is no `seed` statement in material files.

## Open questions

1. The node set beyond the first 25: driven by rebuilding materialab's test set.
2. Whether chains of per-texel operations should be fused (evaluated texel by texel without
   storing each intermediate field) to save memory at 4K; the per-operation rounding keeps that
   bit-identical.
