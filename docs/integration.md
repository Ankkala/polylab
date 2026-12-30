# Using PLOB3D models in a game

## Two ways to consume a model

**Run the file at load time.** Include `dist/plob3d.h`, and in one C or C++ file define
`PLOB3D_IMPLEMENTATION` before including it. Then `plob_load` + `plob_run` the text and read
`plob_result_tris`. Running is fast: the 20k-triangle mech takes under a second including
validation, and typical props take a few milliseconds. The result is identical on every
platform, so asset loading stays deterministic even with simulation or lockstep networking.

**Bake at build time.** Run `plob export model.plob -o model.glb`, or a small tool of your own
that uses the library, and convert to the game's format. Use the **build hash**
(`plob_result_build_hash`, or `plob deps`) as the cache key: it changes when the model or any file
it uses changes. The result hash (`plob_result_hash`, `plob hash`) covers the model's own result
only.

**Files the model uses.** The library reads no files. A model names images by relative path
(`plob_program_reference` lists them, known from the text). To bake, or to compute the build hash,
pass a `plob_host` to `plob_run_with`: `resolve` turns a path into an id of your choosing (an
absolute path, an engine resource path), `fetch` returns the bytes. The library decodes PNGs
itself (`plob_png_decode`, also available to you), so every platform gets the same pixels.

**Many models that share parts.** A model that others import (a tank its wreck is made from, a page of
materials) runs once in each run that uses it. To run a folder of models, give every run the same
`plob_refs` (`plob_run_refs`): each file is then run once for all of them, and read once. Free the
results before it.

## What you get

| need | API |
| --- | --- |
| triangles with split vertices, shading normals and UVs | `plob_result_tris`: positions, normals, uvs, indices, `tri_face` (source face of each triangle) |
| the polygons as modeled | `plob_result_mesh` |
| materials | `plob_mesh.face_material` + `plob_result_material` (color, metallic, roughness, emission, texture name) |
| parts (hull, turret, wheel) | tags: `plob_result_face_has_tag(r, face, tag)`. Use `tri_face` to split triangles into parts. |
| attachment points (turret pivot, muzzles, exhausts, lights) | markers: `plob_result_marker` → name, position, direction, properties |
| the model's own data for the game (what an emitter emits, a light's color) | marker properties: `marker 'smoke', at: ..., props: { rate: 15 }`, read with `plob_value_get(marker.props, "rate")` |
| hard edges for outlines or effects | `plob_result_edge_flags` (sharp, seam, crease) |

A typical vehicle tags its moving parts (`tag: 'turret'`) and places a marker at each pivot. The
game splits the triangles by tag into submeshes and rotates each submesh about its marker.

## Coordinates

PLOB3D is meters, right-handed, **Z up**, with the model's front facing **−Y**. Faces wind
counter-clockwise from outside. Convert once at load time to the game's convention. For a Y-up
engine use (x, y, z) → (x, z, −y), as the glTF export does. If the game's handedness differs,
mirror one axis and reverse the triangle winding.

## Determinism notes

- Compile the implementation file without `-ffast-math`. The sources turn off FMA contraction
  themselves: `#pragma STDC FP_CONTRACT OFF` for clang and MSVC, and
  `#pragma GCC optimize("fp-contract=off")` for GCC, which ignores the standard pragma. Default
  builds of both compilers are therefore fine. A command-line `-ffp-contract=fast` overrides
  clang's pragma. The library checks the build and the floating-point environment on every run
  and reports `fp-environment` instead of producing results that could differ between machines.
- If the game sets flush-to-zero or a non-default rounding mode for its own code (some audio and
  physics middleware does), restore the defaults around `plob_run`.
- Versions: the first line of a model names its format version. A library build implements
  specific versions (`plob_supported_versions`). Keep the library version in step with the
  assets, or bake.
