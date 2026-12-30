# Polylab

3D modeling for humans and agents. **PLOB3D** (Polylab object 3D) is a plain-text model format in
which a file holds the *steps* that make a model, written the way a person box-models in
Blender: add a primitive, select faces, extrude, inset, loop cut, bevel, mirror, array.

```
plob3d 0.1
# A wooden chair, box-modeled from a single seat slab.
let W = 0.44, D = 0.42, LEG = 0.04
let lx = W / 2 - LEG, ly = D / 2 - LEG

add.cube size: [W, D, 0.04], at: [0, 0, 0.43]
loopCut x: [-lx, lx]
loopCut y: [-ly, ly]
select.faces normal: '-z', where: f => abs(f.x) > lx and abs(f.y) > ly, expect: 4
extrude 0.41                              # four legs
scale [0.8, 0.8, 1], pivot: 'individual'  # taper each leg
```

The text is the model's source code. It diffs and reviews like code, and anyone can edit it,
person or program. An engine runs the steps and produces the mesh, bit for bit the same on
every platform.

- **The format** is specified in [`spec/`](spec/README.md): syntax, expressions, the mesh model,
  every operation, validation, output, and the deterministic numerics. Files declare their
  version on the first line.
- **The library** is C11 with no dependencies. It is also available as one header,
  [`dist/plob3d.h`](dist/plob3d.h), for C and C++. It parses a file, runs it, and hands you
  polygons, render-ready triangles with shading normals, materials, tags (named parts) and
  markers (attachment points).
- **`plob`**, the command-line tool for agents: check a file, render a contact sheet with the
  selection highlighted, list steps, export OBJ/glTF, print the conformance hash.
- **Materials** (`.plobmat`) describe tiling PBR materials as text node graphs: noise, patterns,
  levels, blends, warps, blurs, normal and AO from height. They evaluate to the same channel
  images on every platform ([`spec/materials.md`](spec/materials.md)). Models use them
  (`material.define 'brick', from: 'materials/red_brick.plobmat'`), at real-world scale, in
  renders, exports (glTF PBR with tangents) and bakes. Materials can be additive (`alpha: 'add'`)
  and animated (`material.animate`: scrolling and flipbook UVs, exported to glTF as texture
  transforms with an animation).
- **Scenes** are models too: `instance 'crate_1', of: 'props/crate.plob', at: [2, 0, 0]` places a
  prop by reference (with params), `object 'x', import: '...'` copies one in to edit. glTF exports
  keep instances as nodes sharing meshes, ready for an engine's scene instances.
- **Polylab Studio** (`plob-studio`) is a desktop viewer. It lists the steps on the left, shows
  the model after any step with that step's selection, and reloads whenever the file changes.
  Opened on a `.plobmat` file it shows the file's code beside the material's contact sheet: select
  a line to see that node by itself, try other values of its params, and change the time of day,
  overcast, exposure and light angle to see the material under other lighting. It never saves:
  edit the file anywhere to keep a change, and the view follows.

## Build

```sh
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build
ctest --test-dir build            # unit tests, numerics, renderer, conformance hashes
```

The studio is built when raylib is found (`brew install raylib`). Regenerate the single header
with `scripts/amalgamate.py`.

## The command-line tool

```sh
plob check models/tank.plob           # diagnostics + summary; exit 1 on errors (--json for tools)
plob render models/tank.plob          # out/tank.png: front/right/top with coordinate grids, 3 perspectives
plob render models/tank.plob --at 12 --focus   # the state after step 12, framed on its selection
plob uv models/car.plob               # out/car.uv.png: UV layout over the textures, pixel rulers
plob bake models/car.plob             # run the bakes: out/bake/models/car.carTex.png
plob steps models/tank.plob           # one line per step: counts and selection after it
plob unused models/tank.plob          # steps the model would be the same without (painted over later, ...)
plob watch models/tank.plob           # re-render on every save (of the model or its textures)
plob export models/tank.plob -o tank.glb   # or .obj; Y-up, textures embedded, markers as glTF nodes
plob ops [name]                       # the vocabulary: every operation and its options
plob hash models/*.plob               # canonical result hashes
plob mat check models/materials/red_brick.plobmat    # a material: diagnostics, channels, params, nodes
plob mat render models/materials/red_brick.plobmat   # out/mat/red_brick.png: cube, sphere, tiles, raking light, maps
plob mat render models/materials/red_brick.plobmat --view raking   # one of the views, larger
plob mat export models/materials/red_brick.plobmat   # its maps: out/mat/red_brick.baseColor.png, ...
```

The workflow for an agent: write steps up to a selection, `plob render`, look at what's red,
write the next step. [docs/agent-guide.md](docs/agent-guide.md) is the guide to give an agent.

## Using the library

```c
#define PLOB3D_IMPLEMENTATION   /* in one file, when using dist/plob3d.h */
#include "plob3d.h"

plob_program *p = plob_load(text, len, "tank.plob");
plob_result *r = plob_run(p, PLOB_ALL_STEPS);
if (plob_result_ok(r)) {
    plob_tris t;
    plob_result_tris(r, &t);          /* positions, normals, uvs, indices, source face per tri */
    for (int i = 0; i < plob_result_marker_count(r); i++) {
        plob_marker m = plob_result_marker(r, i);   /* "turret_pivot", "muzzle", ... */
    }
}
for (int i = 0; i < plob_result_diag_count(r); i++) { const plob_diag *d = plob_result_diag(r, i); }
plob_result_free(r);
plob_program_free(p);
```

Faces carry their material and tags, so a game can split a vehicle into parts (`turret`, `hull`)
and rotate them about their markers.

## Determinism

Every engine and platform produces the same bits from the same file. Arithmetic is IEEE 754
binary64, never fused or reordered. Sine, cosine, pow and the rest are the library's own,
defined in the spec rather than taken from the platform. Iteration orders are defined. Number
literals convert exactly. The library refuses to run in a build or floating-point environment
that would break this. One example is clang's default FMA contraction on ARM64, which on its own
makes ARM and x86 results differ. The conformance suite pins a hash for every test model, and
the same hashes come out on ARM64 and x86-64, at -O0 and -O3. [DESIGN.md](DESIGN.md) explains
the reasoning.

## Layout

```
spec/        the specification
src/         the library: parse.c eval.c (language), mesh.c (storage, adjacency), ops_*.c topo.c
             (operations), validate.c, tri.c (triangles, normals), engine.c (runner, API), dmath.c
tools/       plob CLI (plob.c, view.c, export.c) and its software renderer; studio/ the desktop app
tests/       unit tests and the conformance suite (tests/conformance/expected.txt)
models/      example models (most ported from polylab v1): sources only
out/         what the tools make: renders, UV sheets, baked textures (out/bake/); not in git
dist/        the generated single-header library
scripts/     amalgamate.py, convert_v1.py (polylab v1 .poly to PLOB3D)
```
