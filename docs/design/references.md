# Design: files that use other files

Status: **built** (milestones 1 and 5), specified in spec/files.md, model.md, operations.md
(`object ..., import:`, `instance`, transforms of instances) and output.md, which are normative
where they differ from this document. Built differently or not yet: a referenced model's error
is reported at the referencing step with the file and line in its message (no structured chain
on `plob_diag` yet); changing UVs of faces with an imported baked texture doesn't warn yet;
mesh objects' transforms stay the identity (no object-mode transforms of meshes); a nested
instance's markers are named `instance.marker` when imported; `plob render` and Studio draw
instances in their materials' plain colors.

A model or material is text in source control, and it can build on other files:

| from | uses | example |
| --- | --- | --- |
| a model | an image | a texture page, a scanned decal (`texture 'x', file:` today) |
| a model | a material | `material.define 'brick', from: 'materials/red_brick.plobmat'` ([materials.md](materials.md)) |
| a model | a model, **as geometry** | start a variant from a base crate, then edit it |
| a model | a model, **as an instance** | a level or scene placed out of props; the prop stays one asset |
| a material | an image | a scanned height map as a node input |
| a material | a material | moss blended over brick (a graph used inside another) |

This document settles how those references work, once, for all of them.

## The library still reads no files

The library takes text and gives results. The program that uses it (the `plob` tools, Studio, a
game's asset script, a Godot import plugin) owns the files. This keeps the library embeddable
anywhere. A game has its own virtual filesystem, packed archives or resource system (Godot's
`res://`), and an import plugin must go through it so the engine can track dependencies and
reimport when a file changes. It also keeps determinism defined over *content*: the same bytes
give the same result, wherever they came from.

### Resolving: identity, then bytes

The host supplies two callbacks:

```c
/* The file `path` (as written) referenced from the file with id `from`: its id, a string the host
 * chooses that is equal for equal files (a canonical absolute path, a res:// path, an archive
 * entry). Nonzero on failure, with a message. */
typedef int (*plob_resolve)(void *user, const char *from, const char *path,
                            char *id, size_t idlen, char *err, size_t errlen);
/* The bytes of the file `id`. They stay valid until the result is freed. */
typedef int (*plob_fetch)(void *user, const char *id, plob_bytes *out, char *err, size_t errlen);
```

- The root file's id is the name the host gives `plob_load`. A nested file (the material that
  `crate.plob` uses) gets its id from `plob_resolve`, and that id is the `from` for its own
  references. So relative paths resolve correctly at any depth, and `props/crate.plob` from
  `levels/a.plob` and `../props/crate.plob` from `levels/x/b.plob` are recognized as one file.
- The **id is the key** for cycle detection, for the cache and for diagnostics. Resolving and
  fetching are separate, so 400 instances of one crate are 400 cheap resolves and one fetch.
- **Ids are host-specific and never enter a hash.** Hashes use the paths as written and the
  content of the files (see "Hashes"), so they are the same on every machine.
- **Cycles** (a file that ends up using itself) are an error at the reference that closes the
  cycle, naming the chain.

### Paths

Paths are kept exactly as written and must be portable:

- relative to the referencing file; no absolute paths, drive letters or backslashes; segments
  separated by `/`, none empty;
- `..` is allowed (`../materials/brick.plobmat`); the tools refuse paths that leave the project
  root (the directory with `.git`, as for `out/bake/`);
- **exact case**: the tools check the on-disk name even on case-insensitive filesystems, so a
  path that works on a Mac doesn't fail on Linux CI;
- `#` is reserved for naming an object inside a model (`'parts/hull.plob#low'`), so file names
  can't contain it;
- a path is a **string literal** in the file, never an expression, so the references of a file
  are known from its text alone (see "Parameters").

### Images arrive as bytes

For images the host passes the file's bytes and the library decodes them with its own PNG
decoder. Today the host decodes and passes RGBA8, which loses the precision of 16-bit normal and
height maps and leaves decoding to whatever decoder the host has.

- Every PNG: all color types and bit depths, interlaced or not. Samples are used as stored:
  `gAMA`, `cHRM`, `sRGB` and `iCCP` chunks are ignored, and the color space comes from the
  declaration (`texture ..., space: 'srgb'` or `'linear'`; materials' `image` node likewise).
- Lossy formats (JPEG) are rejected as inputs to anything whose result is pinned, because their
  decoders don't agree bit for bit.

### When references are resolved

- `plob_load` lists a file's references from its text (`plob_program_reference_count` /
  `_reference`: kind and path). A host can fetch them in parallel, and an importer can declare them
  as dependencies to its engine, before anything runs.
- A reference is resolved **by the step that needs its content**, and a missing or unreadable file
  fails that step with the error `unresolved`, naming the path:
  - `object ..., import:` needs the model (it runs it and copies the geometry);
  - `instance` needs the model's result (its bounds, its exported objects);
  - `material.define ..., from:` needs the material file's **header** (its tile and parameters),
    because world-space UV projections use the tile;
  - image files and material *pixels* are only needed by bakes, renders and exports, which
    resolve them when they run.
- So a model with only image textures still runs without a resolver, as `plob_run` does today,
  but a model using material files, imports or instances needs one.
- **One evaluation per file and parameter set.** A scene with 400 instances of one crate runs the
  crate once. The library caches referenced results by id and parameters for the lifetime of the
  outer result.

### Versions

For the 0.x drafts, **all model files of one run declare the same version**, and all material
files the same material version (see [materials.md](materials.md), Versions). A mismatch is the
error `version`, naming both files. This keeps an engine implementing one version at a time, as
DESIGN.md says. Supporting mixed versions would commit an engine to carrying every version's
semantics side by side; that can be revisited at 1.0.

## Importing a model as geometry

Like Blender's *Append*: the referenced model's geometry is copied in and becomes editable.

```
object 'crate_big', import: 'props/crate.plob', at: [4, 0, 0], scale: 1.5
object 'hull', import: 'parts/hull.plob#low'               # one object of it
```

- The referenced file runs to its end. Its exported objects, or the one named after `#`, are
  copied into the new object: vertices, faces, UVs, attributes, tags, and its markers. An object
  made with `export: false`, a helper such as a collision shape, is copied only when it's named.
- `at:`, `rotate:` and `scale:` place the copy. They apply to the geometry and the markers alike.
- Materials and textures come along under their names. A name that already exists with a
  different definition is an error (`redefined`); `prefix: 'crate_'` renames them on the way in.
- **Textures keep their origin.** A texture is identified by the file it was declared in and its
  name. A prop's low-poly texture baked from its high-poly stays the prop's bake: it is computed
  once, from the prop, and the importing file can't bake into it again (it declares its own
  texture to bake into). Changing the UVs of faces that use an imported baked texture gives a
  warning, because the image was baked for the original layout.
- After the copy, the geometry belongs to this file. Changes to the referenced file show up the
  next time this file runs, because the import is a step and runs again like every step.

## Instances

Like Blender's *Link* or a collection instance, and like a scene instance in Godot: a reference
placed with a transform, not a copy. You can move, rotate and scale it, but not edit its
geometry. That is what levels and scenes built out of props need, and it keeps each prop a single
asset: fix the crate, and every level that uses it gets the fix.

```
instance 'crate_1', of: 'props/crate.plob', at: [2, 0, 0]
instance 'crate_2', of: 'props/crate.plob', at: [3.2, 0, 0], rotate: [0, 0, 15]
object 'crate_2'                  # an instance is an object: transforms move the whole of it
rotate 'z', 10
extrude 0.1                       # error: 'crate_2' is an instance; import it to edit its geometry
```

- **An instance is an object** of kind *instance*: a reference (path, and parameters if the
  referenced file exposes any) and a **transform**. Objects without vertices are left out of the
  result, except instances.
- **The transform is a 3x4 matrix**, and that is what is stored and hashed. `at:`, `rotate:` and
  `scale:` are only ways to write one, and transform operations compose onto it, so a scale, a
  rotation and another scale (shear) are representable. The spec defines the matrix of each
  input and the order of composition: a new transform applies after the existing one,
  `M' = T · M`, about the pivot.
- **Non-uniform scale and mirroring are allowed**; with a matrix they cost nothing extra. A
  negative determinant (a mirrored prop) is flagged in the result, and consumers must reverse the
  triangle winding. Normals transform by the inverse transpose.
- **Which operations work on an instance**: `move`, `rotate`, `scale`, `moveTo`. Pivots:
  `'origin'` (the world origin), a point, `'cursor'`, `'median'` (the instance's own origin, the
  matrix's translation) and `'bounds'` (the center of its transformed bounding box).
  `'individual'` and `falloff:` are errors, and so is every operation that edits geometry.
  Mirror editing (`symmetry`) doesn't apply to instances.
- **Nesting**: an instance of a model that itself places instances gives a hierarchy. The result
  lists each file's own instances; a consumer walks them recursively, or asks the library to
  flatten.
- **Overrides** are parameters only, at first (`params: { color: 2 }`, see below). Overriding
  materials by name is postponed (see the end).
- **Arrays of instances** are left out of the first version. `array` works on selected faces, and
  making it create objects raises naming, collision and current-object questions better answered
  by a separate operation once props are in use.

## Objects get transforms

Today every object's mesh is in world space. Instances need an object-level transform, and so will
the editor (moving a whole part in Blender's object mode) and games (a turret rotating on its
hull). Mesh objects get a transform too, identity for now, so the result API has one shape for
both kinds. Transform operations act on the transform when the current object is an instance and
on the selected vertices when it is a mesh (as now). Object-mode transforms of mesh objects can
come later without a format break.

**Markers belong to objects.** Today they are file-global, and transforms never move them, so an
import placed with `scale: 1.5` would leave its markers behind, and two imports of one prop would
give the same marker twice. A marker now belongs to the object that was current when it was
defined. Object transforms (instance placement, import placement) move it; vertex edits don't,
just as moving vertices in Blender's edit mode doesn't move an empty parented to the object.
Marker names are unique per object.

## Parameters of models

A model can expose parameters, as materials do: `param size = 1, range: [0.5, 2]`. An import or
instance sets them (`params: { size: 2 }`), and each parameter set is a separate asset for caching
and hashing.

- `param` is a new statement. Parameters are like `let` constants whose value the user of the file
  may replace. The file's values are checked again for each parameter set, and an error caused by
  an override is reported in the referenced file, with the chain of references that led there.
- Reference paths are literals, so a parameter can never change what a file references, and
  "references are known from the text" holds.

## In the result

| need | API (sketch) |
| --- | --- |
| an object's kind and transform | `plob_object { name, exported, kind, transform[12], mirrored }` (3x4, row-major) |
| what an instance refers to | `plob_result_instance(r, obj)` → path as written, id, parameters |
| the referenced result | `plob_result_instance_result(r, obj)` (cached) |
| everything as one mesh | `plob_result_flatten(r, &mesh)`: instances transformed and merged |
| markers per object | `plob_result_marker(r, i)` gains the object index |
| the files a run used | `plob_result_dependency_count` / `_dependency`: id, path as written, content hash |
| a cache key for the whole asset | `plob_result_build_hash(r)` (see Hashes) |

**Diagnostics name their file.** `plob_diag` gains the id of the file it belongs to and the chain
of references from the root file (each as the referencing step), so an error inside a material
used by a prop placed in a level points at the right line of the right file.

A Godot import plugin would import `crate.plob` once as its own scene, and import a level that
places it by creating scene instances of that imported scene at the transforms, so the editor
shows the props as instances it can open, not as baked-in copies. glTF export maps instances to
nodes sharing one mesh, which glTF supports directly.

## Hashes

Two hashes, with different jobs:

- **The result hash** (`plob_result_hash`, as today) describes what the run computed. It covers
  the copied geometry of imports, and for instances and material references, the reference as
  written (path, parameters, transform). It doesn't cover the content of files the result only
  points to: a scene that places a crate has the same result hash when the crate changes, because
  the scene's result is still "a crate here". Texture images enter it as their paths, as today.
  It is still a function of text: the file's own and that of the files whose content the
  computation used (imports, material headers). spec/README.md's "a function of the file's text
  only" is restated to say so.
- **The build hash** (`plob_result_build_hash`) is the cache key for everything derived from the
  asset (exports, bakes, engine imports). It combines the result hash with the **content hashes
  of every file used, transitively**: an image is the hash of its bytes; a material is the hash of
  its bytes and the content hashes of what it uses; a model is the hash of its bytes, its
  parameters and the content hashes of what it uses. Changing an image a material uses, three
  references deep, changes the build hash of every scene that places the prop. Computing it
  resolves every reference.

The conformance suite gains small multi-file cases (a scene, its props, a material, an image),
resolved from a directory, pinning both hashes.

## Tools

- `plob check`, `render`, `export` resolve references relative to the file, from disk, with the
  path rules above.
- `plob deps FILE` lists the files a model uses, recursively, for build scripts.
- Renders draw instances; Studio shows instance objects and can open the referenced file.

## Decided after review

- Transforms are stored as matrices; non-uniform scale and mirroring are allowed (above).
- Instance overrides are parameters only, at first.
- `export: false` objects aren't instanced, and are imported only by name (at first they couldn't be:
  a variant had to make its base's collision shape again).
- One model version and one material version per run, for 0.x.

## Postponed

Both can be added later without changing what existing files mean.

- **Moving several instances at once.** For now one instance moves at a time: make it current,
  then transform it. A group that moves together (a stack of crates) is better as its own small
  scene file placed as one instance, which is how Godot scenes and Blender collection instances
  group things. Transforming many in one step needs a selection of objects (`select.objects`),
  which the language doesn't have yet.
- **Material overrides by name per instance** (a red and a blue crate without the prop exposing a
  parameter). Blender does this by linking a material slot to the object instead of the mesh, or
  with library overrides of linked assets; Godot has per-instance surface material overrides.
  glTF has no per-node override, so an export would duplicate the mesh or use
  `KHR_materials_variants`. Parameters cover the variants a prop is designed for.
