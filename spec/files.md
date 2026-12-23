# Files a model uses

A model can name other files: images (`texture 'x', file: '...'`), material files
(`material.define 'x', from: '...'`) and other models (`object 'x', import: '...'`,
`instance 'x', of: '...'`); a material file can name images (`image('...')`). This
chapter says how a file refers to them, how an engine gets them without reading files itself,
how images are decoded, and how the build hash covers them.

## References

A **path argument** (a parameter of type *path* in [operations.md](operations.md): `texture`'s
`file`, `material.define`'s `from`, `material.import`'s `file`, `object`'s `import` and `instance`'s `of`; in a
material file, `image`'s path) must be written as a **string literal**, not an expression, so the files a
model uses are known from its text, whatever its params. The **references** of a file are its
path arguments in text order, each with its kind (*image*, *material* or *model*) and its path as
written. In `import:`, a `#` ends the path and names one object of the model
(`'parts/hull.plob#low'`); the reference is the path before it.

A path must follow these rules, or loading fails with `path` at the argument:

- it isn't empty and doesn't start with `/` (paths are relative to the file that names them);
- it contains no `\`, no `:` (drive letters, URLs), no `#` (it names an object in `import:`) and
  no control characters;
- its segments, separated by `/`, aren't empty, and none is `.`; `..` is allowed.

Paths are kept exactly as written. Hashes use them as written.

## Resolving (informative)

The reference library reads no files. A host that wants referenced files used supplies a
**resolver** (`plob_host` in `plob3d.h`) with two functions:

- **resolve**: from the id of the referencing file and a path as written, the **id** of the file.
  An id is a string the host chooses that is equal for equal files (an absolute path, an engine
  resource path, an archive entry). The root file's id is the name given to `plob_load`; a
  material file's images resolve from the material file's id.
- **fetch**: the bytes of an id.

Ids are host-specific and never enter a hash. The reference tools resolve against the
referencing file's directory and also require that every segment matches the name on disk
exactly, including case, and that the file stays inside the project (the nearest directory above
the model that contains `.git`).

Running a model reads the material files it defines materials from (`material.define ...,
from:`) and the models it imports, places or takes materials from (and theirs), each at its step, and
no images. A bake reads the file textures it samples
([bake.md](bake.md)), evaluating a material file reads the images it uses, and the build hash
reads every reference, transitively.

## Images

An image file is a PNG ([RFC 2083](https://www.rfc-editor.org/rfc/rfc2083) / ISO 15948). An
engine decodes it to an array of **samples**: rows top to bottom, four 16-bit unsigned integers per
pixel (R, G, B, A). The PNG format is lossless, so every correct decoder gets the same samples:

- All color types (gray, RGB, palette, gray + alpha, RGBA), all bit depths they allow, and both
  interlace methods (none and Adam7).
- A sample of depth d becomes `v * 65535 / (2^d - 1)`, an integer for every allowed depth (× 257
  for 8 bits). Gray gives R = G = B. Without an alpha channel, A is 65535.
- Palette images take R, G, B from `PLTE` and A from `tRNS` (65535 for entries it doesn't cover).
  A palette index outside `PLTE` is opaque black.
- A `tRNS` color in a gray or RGB image makes pixels with exactly that color (compared at the
  file's bit depth) transparent: A = 0.
- **Key**: a texture that declares `key: k` makes palette index k transparent (A = 0), whatever
  `tRNS` says. This is how texture pages that mark holes with a color, not with transparency, are
  used (cutout materials).
- Ancillary chunks are ignored, including `gAMA`, `cHRM`, `sRGB` and `iCCP`: samples are used as
  stored, and the declaration says what they mean (below).
- A file that isn't a valid PNG (bad signature, CRC, compressed data or size; an unknown critical
  chunk; a size above 16384 on a side or 2^26 pixels) is an error for whatever reads it.

Lossy formats aren't accepted, because their decoders don't agree bit for bit.

### Color spaces

A texture declares the color space of its samples with `space:`:

- `'srgb'` (the default): a sample s means the linear value `LIN(s / 65535)`, with
  `LIN(x) = x / 12.92` if `x <= 0.04045`, else `pow((x + 0.055) / 1.055, 2.4)`
  ([numerics.md](numerics.md) `pow`).
- `'linear'`: s means `s / 65535`.

Alpha is linear in both.

## The build hash

The result hash ([output.md](output.md)) covers what a run computes, and image paths as written.
The **build hash** also covers the content of every file the model uses, so it changes when any
of them does: it is the cache key for anything built from the model (exports, bakes, an engine's
import). It is the 64-bit FNV-1a ([output.md](output.md)) of:

```
str  "plob3d-build"
str  result hash                       16 lowercase hex digits
u32  reference count
     per reference, in text order:
str  kind                              "image" or "material"
str  path as written
str  content hash                      16 lowercase hex digits
```

The **content hash** of an image is the FNV-1a 64 of its bytes. Those of material files and
models cover the files they use too, so the build hash changes when an image a material uses
does, or a prop placed in a scene, three references deep:

```
str  "plobmat-content"
str  bytes hash                        FNV-1a 64 of the file's bytes, 16 lowercase hex digits
u32  reference count                   the material file's references
     per reference, in text order: str kind, str path as written, str content hash
```

A model's is the same with `"plob3d-content"` and the model's references (whatever params it is
given: paths are literals). Computing a build hash reads every file it covers once; a file that
leads back to itself is an error.

## Versions

All the models of one run declare the same version, and all its material files the same material
version: a referenced file declaring another is the error `version` at the referencing step.
