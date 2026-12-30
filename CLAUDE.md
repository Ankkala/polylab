# Polylab

PLOB3D: a text 3D model format made of modeling steps, its C library, the `plob` CLI and the
Polylab Studio viewer. Start with README.md, DESIGN.md (the reasons behind the design) and
spec/README.md.

## Build and test

    cmake -S . -B build -G Ninja && cmake --build build && ctest --test-dir build --output-on-failure

Quick builds without CMake (the library refuses to run if built with FMA contraction):

    cc -std=c11 -O2 -ffp-contract=off -Isrc -Itools src/*.c tools/*.c -o build/plob

Cross-CPU check, which is the whole point of the design. Run it after any change to the
library:

    cc -std=c11 -O2 -arch x86_64 -ffp-contract=off -Isrc src/*.c tests/unit/test_conformance.c -o build/tc_x86 && arch -x86_64 build/tc_x86

Linux sanitizer check, also after library changes (macOS's AddressSanitizer has no leak checking):
the tests under ASan with leak checking and UBSan, with GCC and clang, and the single header
compiled with warnings as errors, in Docker (colima works). CI's `sanitize` job runs the same.

    scripts/sanitize_linux.sh

## Rules for changing the library

- **Spec first.** A behavior change goes into `spec/` in the same change. The spec, the
  conformance suite (`tests/conformance/expected.txt`) and the code must agree.
- **Hashes are the contract.** `test_conformance` pins the result hash of every file in
  `tests/conformance/` and `models/`. A change that alters any hash changes the format. Only do
  it on purpose, say so, and regenerate with `build/plob hash tests/conformance/*.plob models/*.plob`
  (keep the two header comment lines). Materials: `tests/conformance/materials.txt`, regenerated
  with `build/test_conformance --print-materials`; bakes and build hashes likewise with
  `--print-bakes` (bakes.txt) and `--print-builds` (builds.txt).
- **Determinism.** In `src/`:
  - Never use libm beyond `sqrt` and `fabs`. Use `dm_*` (dmath.h), with degrees.
  - Never iterate a hash map to produce output (imap is for lookups), never use `qsort` (use
    `pl_sort_ints`, which is stable), never compare pointers.
  - Evaluate formulas in a fixed order. Every source file includes internal.h first, for the
    `FP_CONTRACT OFF` pragma.
  - New elements are appended in a defined order. Document that order in spec/operations.md.
- **setjmp.** Errors `longjmp` out of operations (`pl_fail`). Locals that change between a
  `setjmp` and its `longjmp` and are read afterwards must be `volatile` (see `pl_eval`,
  `parser`).
- **Adjacency is a cache.** `mesh_adj` rebuilds it from the current faces. Don't use edge
  indices or `mesh_edge` lookups after you've started changing faces in an operation: snapshot
  what you need first, by vertex pairs (bevel does this).
- Memory: temporaries go in `c->scratch` (freed after each step). Whatever a result keeps lives
  in its arenas (`c->keep`, `r->out`), a program's in its arena: a growing array there grows with
  `PL_ARENA_RESERVE`, so nothing but the arena needs freeing. Meshes are the one exception:
  their arrays are realloc'd and freed with `mesh_free`.
- C11 that also compiles as C++ (the amalgamated header `dist/plob3d.h` is used from C++): cast
  `void *`, no designated initializers, and no struct member named like a type.
- After library changes, run `scripts/amalgamate.py`.

## Layout

- `src/`: the library. parse.c and eval.c are the language. ops.c is the operation table (names,
  parameters). The operations are in ops_basic.c, ops_prim.c, ops_select.c, ops_xform.c,
  topo.c, ops_cut.c, ops_mod.c, ops_bevel.c and ops_uv.c (UVs, and declaring bakes). mesh.c is
  storage and adjacency, validate.c the checks, intersect.c the finished model's intersection
  checks, tri.c the triangulation and normals, engine.c the runner and API, dmath.c the numerics,
  util.c memory, containers, sorting and hashing.
  bake.c is the baker, image.c the PNG decoder, mat.c the material language (its nodes and the
  staged evaluator), refs.c imports and instances (models using models, the reference cache,
  flattening).
- `tools/`: the `plob` CLI (plob.c, view.c, export.c, unused.c, uvsheet.c for `plob uv`, bakecmd.c for
  `plob bake`, matcmd.c and matview.c for `plob mat`, matpreview.c for drawing models' material
  files, textures.c to load texture files, paths.c for where they are and the host resolver),
  the software
  renderer (render.c, png.c, png_read.c, render_font.c), and `tools/studio/`, the raylib desktop
  viewer (material.c is its material view, on matview.c's contact sheet).
- `models/`: example models, sources only; `models/materials/` example materials (`.plobmat`). Everything the tools make (renders, UV sheets, baked
  textures in `out/bake/`) goes to `out/`, which isn't in git.
- `tests/unit/`: test_lang (language and diagnostics), test_conformance (models, bakes and
  materials), test_dmath, test_render, test_bake, test_image (PNG decoding), test_mat (materials).
- `docs/agent-guide.md`: how to write models (give it to agents doing modeling work).
- `docs/design/`: the designs of file references and instances and of the material language, both
  mostly built. Their status lines say what isn't yet and what was built differently; where they
  differ from `spec/`, the spec holds. Read them before working in those areas.

## Writing models

Follow docs/agent-guide.md. Check visually: `build/plob render FILE` writes `out/NAME.png`,
which you can view.
