# Polylab 2: design decisions

This file records the decisions behind the project and why they were made. The normative
definition of the format is `spec/`. This file explains how we arrived at it.

## What carries over from polylab v1, and what changes

v1 (`../polylab`, TypeScript) showed that the idea works. A model is a script of modeling steps,
like box modeling in Blender. Each step is validated, and a multi-view render with the selection
highlighted lets an agent check its work before it writes the next line. The language stays much
the same: `let` constants, one-expression lambdas used as selection predicates, operation lines
with positional and named arguments, `expect:` counts on selections, tags, and no loops,
conditionals or procedures.

Changes:

| v1 | v2 | why |
| --- | --- | --- |
| no version | first line `plob3d 0.1` | an engine interprets a file by exactly one version of the spec |
| TypeScript | C11 library + CLI | portable, embeddable in the game (C++), single-header distribution |
| `Math.sin` etc. | own elementary functions (`src/dmath.c`) | libm differs between platforms; see Determinism |
| `sin(radians(x))` | `sind(x)` etc., degrees only | operations speak degrees; degree reduction is exact (`sind(90)` is exactly 1). There are no radian trig functions, so `sin(radians(x))` can't be written by habit and silently mean something else |
| any number literal | at most 15 significant digits, exponent within ±22 | makes the decimal-to-binary conversion one exact IEEE operation (Clinger's fast path), so it is trivially identical everywhere |
| implicit element order | every operation specifies the order of the elements it creates | output arrays are part of the result, so they have to be bit-identical too |
| materialab textures (GLSL) | material files (`.plobmat`), evaluated by the library | the same pixels on every platform, without a GPU; see Materials |
| baking | `bake` steps, computed by the library | the same pixels for every consumer; see Texturing and baking |
| decals, show film | out of scope for 0.1 | game assets first. These can come back as separate layers later |
| — | `marker` points | the game needs attachment points (turret pivot, muzzles, exhausts), with properties for what isn't geometry (Blender's custom properties, glTF's `extras`): the format carries them without giving them a meaning |

## Determinism

Requirement: the same file gives bit-identical geometry (positions, topology, element order,
normals, UVs) on every OS, compiler and CPU.

IEEE 754 already defines `+ - * /` and `sqrt` on binary64 exactly: each result is the correctly
rounded value of the true result. Every CPU we care about (x86-64 SSE2, ARM64 NEON/VFP, WASM)
implements this in hardware, so software floating point isn't needed for the arithmetic itself.
Cross-platform differences come from four other places, and we deal with each one:

1. **The compiler rewrites arithmetic.** Contraction of `a*b+c` into a fused multiply-add
   happens by default in clang on ARM64, and in GCC whenever it isn't in strict ISO mode. Other
   sources are x87 excess precision on 32-bit x86 and `-ffast-math` reassociation. We verified the
   first one on this machine: `0.1*3.0 - 0.3` gives `0x1p-55` on arm64 and `0x1p-54` on x86-64.
   Countermeasures:
   - `#pragma STDC FP_CONTRACT OFF` in every source file, and
     `#pragma GCC optimize("fp-contract=off")` for GCC, which ignores the standard pragma.
   - A compile-time `#error` under `__FAST_MATH__` or when `FLT_EVAL_METHOD != 0`.
   - The build flags `-ffp-contract=off` and `/fp:precise /fp:contract-`.
   - A run-time probe (`dm_check_environment`) that refuses to run when contraction, a
     non-default rounding mode, flush-to-zero or excess precision is detected. The probe sits in
     the same translation unit as the engine, so it sees the same flags.
2. **The math library differs** (`sin`, `pow`, `exp` aren't correctly rounded and vary between
   libms). We use our own functions, built only from the five exact operations, with their
   algorithms and constants written into the spec (`spec/numerics.md`). This is also what lets a
   JavaScript or Rust implementation match bit for bit.
3. **The floating-point environment** (rounding mode, FTZ/DAZ set by a host game for
   performance). This is probed at run time.
4. **Our own code.** No iteration over hash tables in hash order, no `qsort` (it isn't stable,
   and libcs differ), no pointer comparisons, no uninitialized reads, no parallel reductions.
   Every loop runs in a specified order.

Then we verify. The conformance suite (`tests/conformance/`) pins a hash of the canonical
serialization of each model's result. The same hashes come out of Apple clang on arm64 and
x86-64, at -O0 through -O3, and of GCC 14 on aarch64 and x86-64 Linux, both with default flags.
A build with `-ffp-contract=fast` is refused at run time.

Software floating point (SoftFloat-style) was considered and rejected for the reference
implementation. It would be 20–50× slower, which hurts the edit-render loop, and it gives
nothing that IEEE hardware plus the measures above doesn't. Because the spec is written in terms
of IEEE binary64 operations, a soft-float build stays possible for a platform that can't
guarantee strict IEEE behaviour.

Fixed-point arithmetic was also considered. It is immune to compiler flags, but it makes normals,
rotations, subdivision and anything solver-like (UV unwrapping) awkward and lossy, and other
languages would have to reimplement the exact fixed-point formats. binary64 is the format every
language already has.

## Versioning

The first line of a file is `plob3d MAJOR.MINOR`. An engine lists the exact versions it
implements, and implementing a version means producing the exact geometry the spec and
conformance suite define for it. Engines don't have to support old versions. While the major
version is 0 nothing is frozen. `1.0` will be the first stable version.

## Architecture

```
src/        the library: front end (lex, parse, eval), mesh, operations, validator, output, API
tools/      plob CLI (check / render / export / hash / steps) and the software renderer
spec/       the format specification (normative)
tests/      unit tests and the conformance suite
models/     example models
dist/       generated single-header library (scripts/amalgamate.py)
```

- The library is C11 that also compiles as C++. It has no dependencies beyond libc, and
  allocation can be hooked. It is distributed as one header in the stb style (`dist/plob3d.h`,
  `#define PLOB3D_IMPLEMENTATION` in one file).
- Mesh: face-vertex lists (each face is a loop of vertex indices, counter-clockwise seen from
  outside) plus loose edges. Edges and adjacency are derived on demand. Element order is the
  array order: operations append new elements in a specified order, and deletion keeps the
  relative order of the survivors.
- Values in a file don't depend on geometry. `let` constants and operation arguments are
  evaluated, and type-checked, before anything is modeled, so a mistyped option fails at load
  time. The only code that reads geometry is predicates (`where: f => ...`), which see read-only
  element views.
- Errors in operations stop the run at that step. The CLI shows the state before the failing
  step, which it gets by re-running to step N-1. The engine is deterministic and fast, so it
  doesn't need to keep per-step snapshots.

## Texturing and baking

Scope: the library turns a file into geometry, UVs, material and texture references, and baked
images. It reads no files: when it needs one (an image a bake samples), the host's resolver gives
it the bytes and the library decodes them itself, so bakes don't depend on the host's PNG decoder
(spec/files.md). Consumers (an offline asset script, an engine importer) supply the files and
write the images. The tools do this for our own workflow.

- **Objects.** A file can build several named meshes (`object 'high'`). A high-poly detail
  model and its low-poly game model live in one file. Helper objects are marked
  `export: false`.
- **Textures** are declared with a path and a pixel size. A texture without a path is produced
  by a bake. UVs are normalized, glTF style (v down), because that is what consumers want.
  World-space projections divide by the texture's real-world tile size, so tiling textures
  repeat at scale.
- **Atlases** (remaking a model that uses an existing texture page): `uv.fit pixels: [...]`
  places faces on a pixel rectangle.
- **Unique layouts for baking**: `uv.unwrap` (angle-based charts, packed at one texel
  density) and `uv.pack`.
- **Cutting keeps the mapping.** A point cut into an edge gets the UVs (and colors) between its ends',
  so a surface can be mapped while it is simple and shaped afterwards, as in Blender.
- **Shared texture space.** Mirror, array and duplicate keep UVs, so model-half-then-mirror
  shares texels naturally. `uv.mirror` copies UVs from mirror-image faces after the fact.
  `uv.pack` treats islands with identical UVs as instances of one placement, so repacking
  keeps the sharing.
- **Tiling** works through UVs outside 0..1. A wall that is 2 m long maps onto two repeats
  (`uv.fit rect: [0, 0, 2, 1]`).
- **Bakes** render a source object onto the selected (*owner*) faces of the current object.
  Ownership is first-owner-face, first-tile-repeat. That one rule covers unique atlases,
  mirrored halves (only the owning half is baked) and tiles (one module is baked, every wall
  repeats it).
- **The baker** is in the library, so every consumer gets the same pixels from the same file,
  and it is deterministic: per-texel seeded sampling, so threads don't affect the result.
  `plob_run` only records bakes, because they are slow. `plob_bake` computes them, row ranges
  can run in parallel. The tools write baked textures to `out/bake/`, never next to the model:
  they are build outputs of the `.plob`, like a compiled binary of its source, so they stay out of
  version control and can't go stale there.

## Materials

A material file (`.plobmat`, spec/materials.md) is a tiling PBR material as a node graph, written
as `let`s in the model language: text that diffs and reviews, in place of materialab's GLSL. The
library evaluates it on the CPU, so every consumer gets the same maps.

- **binary32 between operations.** Every node rounds its result to binary32, texel by texel. Maps
  end up in 8 or 16 bits, so binary32 is plenty, it halves memory at 4K, and because each value is
  defined per operation, an engine may fuse, reorder or tile the work and still match bit for
  bit. Inside a node the arithmetic is binary64 with our own functions, as in models.
- **Seamless by construction.** Generators fit a whole number of cells into the tile (sizes round
  to fit), lattices wrap, raster reads wrap, and `transform` and `tile` only allow what keeps the
  repeat. No seam fixing afterwards.
- **Coordinate fields, not lambdas.** `pos.x`, `pos.y` and `sample` cover what a per-texel lambda
  would: calling the expression evaluator per texel measured about 1.2 µs, minutes at 4K.
- **The host drives the evaluation.** Evaluation is staged (one node per stage, inputs first); a
  stage's rows are independent, so the host spreads them over its own threads, and buffers are
  freed when no later stage reads them. The library has no threads and reads no files: images
  come through the same resolver as model textures.
- **Its own version line** (`plobmat 0.1`), so materials and models can change at different
  paces, and **one material per file**, so a file is the unit a model refers to.
- **Models use materials by reference** (`material.define 'brick', from: '...plobmat'`). The run
  reads only the file's header, because its tile sets the repeat of world-space UVs; pixels are
  evaluated by whoever needs them (renders, exports, bakes), at the resolution they need. The
  result hash covers the reference and params; the build hash adds the files' content.
- **Models use models** two ways, as in Blender: an *import* copies geometry in (Append), an
  *instance* places a model by reference with a 3x4 transform (Link). Instances keep each prop a
  single asset, so a level gets a fix to its crate, and they map directly onto engine scene
  instances and glTF nodes. The transform is stored as a matrix, not as at/rotate/scale, so
  composing operations (scale, rotate, scale) never loses anything; mirroring is allowed and
  flagged. Referenced models run once per file and params, for as many runs as share them
  (`plob_run_refs`), and a cycle is an error.
- **Params** make a file a family of assets (`param size = 0.6`), set where it is used. Paths stay
  literals, so params never change which files a model uses.
- **Our own tangents.** Normal maps need a tangent frame that the baker, the exporter and the
  engine agree on. Matching MikkTSpace bit for bit would tie the format to one implementation's
  details; instead the library defines per-vertex tangents (spec/output.md), bakes normal maps in
  that frame, and exports them as glTF `TANGENT`, which engines use as given.
- **Animated textures are material data, not geometry.** `material.animate` gives a material a
  UV scroll or a looping flipbook of affine UV transforms (with optional per-frame textures), the
  model Blender's Mapping node and glTF's `KHR_texture_transform` use, so it exports as texture
  transforms plus an animation instead of baked frames. Time belongs to the consumer: renders and
  bakes show time 0, and an engine runs the clock (faster for a fast tank's treads). Exact
  per-frame matrices cover what TRS can't (shears), and per-frame textures what glTF can't.

## Planned

Designs live in `docs/design/` until they are built; their status lines say what is built and
what isn't yet:

- [references.md](docs/design/references.md): files that use other files (built: imports,
  instances, params, material files, images through the host's resolver; not yet: a structured
  reference chain on diagnostics, object-mode transforms of meshes).
- [materials.md](docs/design/materials.md): the material language, models using materials, and the
  Studio material view are built; not yet: materials inside materials (`material()`,
  `blend.materials`), more nodes (Flemish bond, flood fill, slope blur...), a node editor.

The scope behind them: in principle, anything that can be modeled in Blender (modeling, not
animation or rendering) should eventually be expressible, with workflows built as they are
needed. Designs shouldn't close that off.
