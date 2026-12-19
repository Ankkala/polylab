# PLOB3D 0.1: specification

PLOB3D (Polylab object 3D) is a plain-text 3D model format. A file doesn't store geometry. It
stores the modeling steps that make the geometry: add a cube, select its top face, extrude it,
bevel the edges. An engine runs the steps from top to bottom. The result is one or more named
objects (polygon meshes) with materials, textures, tags (named parts), edge attributes, UVs and
markers, plus bakes: textures rendered from one object onto another's UVs.

**Status: draft.** While the major version is 0, any version may change in any way. Version 1.0
will be the first one frozen.

## Documents

| file | contents |
| --- | --- |
| [syntax.md](syntax.md) | characters, tokens, lines, the grammar |
| [expressions.md](expressions.md) | values, operators, built-in functions, predicates and element views |
| [model.md](model.md) | the mesh being built: elements, their order, attributes, selection, the cursor, groups, markers; how a step runs |
| [operations.md](operations.md) | every operation: parameters, defaults, what it does, the order of what it creates, the selection it leaves |
| [validation.md](validation.md) | topology checks after every step, and on the finished model |
| [output.md](output.md) | the result: triangulation, shading normals, the canonical serialization and its hash |
| [bake.md](bake.md) | baking: how a source object is rendered onto owner faces' UVs into a texture, deterministically |
| [files.md](files.md) | the files a model uses: references and path rules, resolving, decoding images, color spaces, the build hash |
| [materials.md](materials.md) | material files (plobmat): a tiling PBR material as a graph of image operations, evaluated to binary32 channel images |
| [numerics.md](numerics.md) | binary64 arithmetic, the elementary functions, number literals, the random number generator |

## Conformance

An engine **implements PLOB3D 0.1** when, for every file, it does all of the following:

1. It rejects the file at load time exactly when this specification says the file is malformed.
   The rules are in [syntax.md](syntax.md), [expressions.md](expressions.md) and the parameter
   types in [operations.md](operations.md).
2. It stops at the same step with an error exactly when the reference engine does, and runs to
   the end otherwise.
3. It produces a result whose canonical hash ([output.md](output.md)) equals the reference
   engine's.

Point 3 covers the whole result: vertex positions to the last bit, the order of every vertex and
face, the corners of each face, materials, tags, edge attributes, UVs and markers. Two
conforming engines can't produce different geometry from the same file.

Diagnostic messages, warnings and info notes don't affect conformance. Their codes and the
steps they are attributed to are specified, so tools can rely on them, but their wording isn't.

`tests/conformance/` holds the conformance suite: model files and the hash each one must give
(`expected.txt`), and material files with the hash of their channels (`materials.txt`). For the 0.x drafts, the reference engine in this repository together with that
suite is normative wherever these documents leave a detail of arithmetic or ordering open. Every
such gap is a defect in the spec, to be closed before 1.0.

## Versioning

- The first statement of a file is its version line, `plob3d MAJOR.MINOR` (e.g. `plob3d 0.1`).
  Material files have their own versions, `plobmat MAJOR.MINOR` ([materials.md](materials.md)),
  listed by `plob_mat_supported_versions()`.
- The engine interprets the file by exactly that version of this specification. A version
  string is an identifier. No version promises compatibility with another, and any change to
  the result of any file means a new version.
- An engine lists the versions it implements (`plob_supported_versions()` in the reference
  library). It doesn't have to implement old versions. A file declaring a version the engine
  doesn't implement is rejected with the `version` error.

## Determinism

The result is a function of the file's text, and of the text of the material files it defines
materials from, and is the same on every platform. (Bakes and material evaluation also read
image files; their results are a function of the text and those files' bytes,
[files.md](files.md).) Engines
compute in IEEE 754 binary64 with round-to-nearest-even. Operations are never fused (no FMA
contraction), never evaluated in extended precision, and never reordered. Elementary functions
are the ones defined in [numerics.md](numerics.md), never a platform library. Iteration orders
are the ones defined here, never hash-table order. The reference engine checks the floating-point
environment before each run and refuses to run in one that would break this.

## Conventions

- Units are meters. Space is right-handed with **Z up**. A model's front faces −Y, so the front
  view looks along +Y.
- A face's corners run counter-clockwise when seen from outside, which is the side its normal
  points to.
- Angles are degrees everywhere.
- "Ascending order" of elements means ascending index. Where these documents give a formula,
  it is evaluated exactly as written, left to right, one binary64 operation at a time. Vector
  formulas apply component by component in the order x, y, z.
