# Material files (plobmat 0.1)

A material file describes one tile of a tiling PBR material as a graph of image operations, in
the expression language of PLOB3D models ([expressions.md](expressions.md)) with the extensions
below. Evaluating it on a grid of texels gives the channel images (base color, normal, height,
roughness, ...). Evaluation is deterministic: the same file gives the same binary32 values on
every conforming platform. The design behind it is in `docs/design/materials.md`.

## 1. Files

The first statement is the **version line**, `plobmat 0.1`. A file naming another version is
rejected with `version`. The statements, one per line as in models ([syntax.md](syntax.md)):

| statement | |
| --- | --- |
| `graph name, tile:, texel:, height:` | first: the material's name (a string), its tile and grid (§3) |
| `param name = value, range: [lo, hi]` | a parameter: a number, `true`/`false`, or a color `[r, g, b]`; users of the file may override it |
| `let name = expression` | a constant, typically a field |
| `output channel: field, ...` | once: the channels (§7) |

`graph` must come first (`syntax` otherwise) and appear once; `output` must appear once
(`syntax` if missing, `redefined` if repeated). Names are constants (`redefined`). A `param`'s
value and options and `graph`'s arguments are evaluated without names in scope, so they are
numbers, not expressions of parameters. A `let` sees the parameters and `let`s above it.

## 2. Values and fields

Besides the values of [expressions.md](expressions.md), a material has **fields**: a value per
point of the tile. A field has 1 (*gray*), 2 (*vector*) or 3 (*color*) components. Where a field is
expected, a number is a constant gray field, `true`/`false` the constant 1/0, a list of two or
three numbers a constant vector or color, and a list of two or three items that are gray fields
or numbers a field with those components.

A field is **continuous** or **raster**. Raster fields come from `blur`, `normal.fromHeight`,
`ao.fromHeight` and `image`; a node with a raster input is raster. All others are continuous: they
are defined at every point, not only at texels.

**Precision.** Every field-valued operation (each operator, each node) produces binary32 values:
its result per component is computed in binary64 ([numerics.md](numerics.md)) and rounded to
binary32 (round to nearest even). A result that isn't finite in binary32 becomes 0. Inputs are
the binary32 values of the input operations.

## 3. The tile and the grid

`graph name, tile:, texel:, height:`

| parameter | type | default | |
| --- | --- | --- | --- |
| name | string | | pos, req |
| tile | number or [W, H] (meters) | 1 | greater than 0 |
| texel | number (meters) | max(W, H) / 1024 | greater than 0 |
| height | [lo, hi] (meters) | [0, 0.02] | hi > lo |

A field covers the tile `0 <= x < W`, `0 <= y < H` (x right, y down, like UVs) and repeats beyond
it. Evaluating on a **grid** of w × h texels computes each field at the texel centers
`x_i = (W * (2i + 1)) / (2w)`, `y_j = (H * (2j + 1)) / (2h)`, i = 0 .. w−1, j = 0 .. h−1. Texels are
`dx = W / w` by `dy = H / h` meters, generally not square. The **reference grid** is
`max(1, round(W / texel))` by `max(1, round(H / texel))` (at most 16384 each); bakes and the
conformance suite evaluate there.

## 4. Expressions on fields

- **Coordinates**: `pos.x` and `pos.y` are the gray fields of x and y (meters); at a texel, the
  binary32 rounding of `x_i`, `y_j`.
- **Arithmetic** `+ - * / %` and unary `-` apply per component. Operands of equal components
  combine component by component; a gray operand is used for every component of the other; any
  other mix is a `type` error. `%` is `fmod` ([numerics.md](numerics.md)), 0 for a zero divisor.
- **Comparisons** `< > <= >=` of two gray fields give a gray field of 1 or 0. `==`, `!=`, `and`,
  `or` and `not` don't apply to fields (`type`).
- **Built-ins** with a field argument give a field ([expressions.md](expressions.md) defines them
  on numbers; per component, with these rules for values outside their domain): `abs`,
  `sqrt` (of max(x, 0)), `floor`, `ceil`, `round`, `trunc`, `sign`, `exp` (0 for x > 700), `log` (0
  for x <= 0), `sind`, `cosd`, `tand`, `asind` and `acosd` (of x clamped to −1..1), `atand`,
  `pow(x, y)`, `atan2d(y, x)`, `hypot(x, y)`, `min` and `max` (two or more, folded left to right),
  `clamp(x, lo, hi)`: `x < lo ? lo : x > hi ? hi : x`, `lerp(a, b, t)`: `a + (b − a) · t` (t gray or
  matching). Others don't take fields (`type`).
- **Components**: `f.r`, `f.g`, `f.b` (or `.x`, `.y`, `.z`) of a field of more than one component;
  of a gray field, the field itself.
- `color(r, g, b)` and `vector(x, y)` build a field from gray fields (or numbers).
- `rgb('#9b4a36')`: the sRGB hex color as a linear color (a list of three numbers):
  per digit pair `x = v / 255`, `x / 12.92` if `x <= 0.04045`, else `pow((x + 0.055) / 1.055, 2.4)`.
- **Calls of nodes** take positional arguments, then named ones (`noise.fbm(size: 0.4, seed: 2)`).
  A name defined by `let` or `param` hides a node of the same name. An unknown node in a known
  namespace (`noise.fbmm`) is `unknown-name`; an unknown option `unknown-option`; a missing
  required one, or a value out of range, `arguments`.

## 5. Nodes

Below, `(x, y)` is the point being computed (meters), `u = x / W`, `v = y / H`. Results are per §2
(binary32). Seeds are whole numbers, taken as 32-bit two's complement `s`.

**Hash.** For 32-bit unsigned a, b, c (arithmetic modulo 2^32):
`h = a·0x8da6b343 ⊕ b·0xd8163841 ⊕ c·0xcb1ab31f; h ⊕= h >> 16; h ·= 0x7feb352d; h ⊕= h >> 15;
h ·= 0x846ca68b; h ⊕= h >> 16`. `unit(h) = h / 2^32`. `wrap(i, n)` is i modulo n in 0 .. n−1.

**Cells that fit.** A generator's `size` (meters, > 0) becomes `nx = fit(W, size)` cells across and
`ny = fit(H, size)` down, `fit(e, s) = clamp(round(e / s), 1, 65536)`, so every generator repeats
seamlessly (cells stretch a little along an axis the size doesn't divide). Lattice coordinates are
reduced to one period, `X = fmod(u · nx, nx)`, `Y = fmod(v · ny, ny)` (exact, [numerics.md](numerics.md)),
so a generator gives exactly the same value one tile further on; `i0 = floor(X)`, `j0 = floor(Y)`,
`fx = X − i0`, `fy = Y − j0`; a lattice point (i, j) uses `wrap(i, nx)`, `wrap(j, ny)`.
`fade(t) = t·t·t·(t·(t·6 − 15) + 10)`.

### Noise

| node | |
| --- | --- |
| `noise.value(size:, seed: 0)` | value noise: corner values `unit(hash(i, j, s))`; `top = a + (b − a)·sx`, `bot = c + (d − c)·sx`, result `top + (bot − top)·sy` with a, b, c, d the corners (i0, j0), (i0+1, j0), (i0, j0+1), (i0+1, j0+1), `sx = fade(fx)`, `sy = fade(fy)` |
| `noise.perlin(size:, seed: 0)` | gradient noise: `0.5 + 0.70710678118654752 · P(nx, ny, s)` |
| `noise.fbm(size:, octaves: 5, gain: 0.5, seed: 0)` | octaves 1..12, gain in (0, 1]: `0.5 + 0.70710678118654752 · (Σ gain^k · P(nx·2^k, ny·2^k, s + k)) / (Σ gain^k)`, k = 0 .. octaves−1, sums ascending, `gain^k` as a running product from 1 |
| `noise.white(size:, seed: 0)` | `unit(hash(wrap(i0, nx), wrap(j0, ny), s))`: a random value per cell |
| `noise.cells(size:, jitter: 1, seed: 0)` | Worley cells, jitter 0..1; a record `{distance, edge, id}` (below) |

**Gradient noise** `P(nx, ny, s)` at (u, v): with `X = u·nx` etc. as above, for each corner
`(ci, cj) = (i0 + di, j0 + dj)`, di, dj ∈ {0, 1}: `k = hash(wrap(ci, nx), wrap(cj, ny), s) & 7`,
gradient `(GX[k], GY[k])` from `GX = (1, −1, 0, 0, r, −r, r, −r)`, `GY = (0, 0, 1, −1, r, r, −r, −r)`,
`r = 0.70710678118654752`; corner value `GX[k]·(fx − di) + GY[k]·(fy − dj)`; then interpolated as
value noise with `fade`.

**Cells**: for dj = −1 .. 1, then di = −1 .. 1: cell `(cx, cy) = (i0 + di, j0 + dj)`,
`h = hash(wrap(cx, nx), wrap(cy, ny), s)`, its point `(cx + 0.5 + ((h & 0xffff) / 65536 − 0.5)·jitter,
cy + 0.5 + ((h >> 16) / 65536 − 0.5)·jitter)`, `d = sqrt(ddx² + ddy²)` to (X, Y) in lattice units.
Keeping the smallest `f1` (with its cell's `id = wrap(cy, ny)·nx + wrap(cx, nx)`) and the second
smallest `f2` (a d strictly less than f1 replaces it, moving f1 to f2; else strictly less than f2
replaces f2): `distance = f1`, `edge = f2 − f1`, `id`.

### Patterns

| node | |
| --- | --- |
| `pattern.bricks(columns:, rows:, offset: 0.5, mortar: 0.01, bevel: 0)` | courses of bricks; each course shifted by `frac(row · offset)` of a brick |
| `pattern.tiles(columns:, rows:, gap: 0.005, bevel: 0)` | bricks with offset 0 and mortar `gap` |
| `pattern.planks(rows:, length:, gap: 0.003, bevel: 0, seed: 0)` | rows of boards, `fit(W, length)` per row, each row's joints shifted by `unit(hash(row, 0x68bc21eb, s))` of a board |
| `pattern.gradient(axis: 'x', profile: 'ramp')` | `t = frac(u)` (or v for `'y'`); `'ramp'`: t; `'triangle'`: `1 − abs(2t − 1)` |

columns and rows are whole numbers 1..65536; mortar, gap and bevel are meters, not negative.
`frac(t) = t − floor(t)`. Bricks, tiles and planks give a record
`{height, mortar, edge, id, x, y}`: with `bw = W / columns`, `bh = H / rows`, `yy = tw(y, H)`,
`row = clamp(floor(yy / bh), 0, rows − 1)`, shift as above times bw, `xx = tw(x − shift, W)`,
`col = clamp(floor(xx / bw), 0, columns − 1)`, where `tw(a, e) = fmod(a, e)`, plus e if negative,
`lx = xx − col·bw`, `ly = yy − row·bh`, `d = min(lx, bw − lx, ly, bh − ly) − mortar / 2`,
`half = min(bw, bh) / 2 − mortar / 2`:

- `height`: 0 if d <= 0; else `min(1, d / bevel)` if bevel > 0, else 1;
- `mortar`: 1 if d <= 0, else 0;
- `edge`: 0 if d <= 0 or half <= 0; else `1 − min(1, d / half)`;
- `id`: `row · columns + col`; `x`: `lx / bw`; `y`: `ly / bh`.

### Adjusting and combining

| node | per component |
| --- | --- |
| `levels(f, lo: 0, hi: 1, gamma: 1, outLo: 0, outHi: 1)` | `t = clamp((a − lo) / (hi − lo), 0, 1)`; if gamma ≠ 1, `t = pow(t, 1 / gamma)`; `outLo + (outHi − outLo)·t`. hi > lo, gamma > 0 |
| `curve(f, points)` | points `[[x, y], ...]`, at least two, x strictly increasing: `y_0` for `a <= x_0`, `y_n` for `a >= x_n` (the last point), else with k the first index with `a <= x_k`: `y_{k−1} + (y_k − y_{k−1})·((a − x_{k−1}) / (x_k − x_{k−1}))` |
| `gradient(f, colors)` | f gray, colors at least two: `t = clamp(f, 0, 1)`, `s = t·(n − 1)`, `k = min(floor(s), n − 2)`, `c_k + (c_{k+1} − c_k)·(s − k)` |
| `invert(f)` | `1 − f` |
| `mix(a, b, t)` | `a + (b − a)·t` (t gray or matching) |
| `blend(a, b, mode: 'multiply', opacity: 1)` | the mode's `m`: multiply `a·b`; screen `1 − (1 − a)(1 − b)`; overlay `a < 0.5 ? 2ab : 1 − 2(1 − a)(1 − b)`; add `a + b`; subtract `a − b`; lighten `max`; darken `min`; difference `abs(a − b)`; then `a + (m − a)·opacity` (opacity gray) |
| `random(id, seed: 0)` | id gray: `unit(hash(n, 0x2545f491, s))` with n = `floor(id + 0.5)` modulo 2^32 (in 0 .. 2^32 − 1) |

### Space

These read their source `f` at another point (X, Y): a continuous f is computed there (§2), a
raster f is sampled bilinearly (below).

| node | (X, Y) |
| --- | --- |
| `warp(f, dx:, dy:, amount:)` | `(x + (dx − 0.5)·amount, y + (dy − 0.5)·amount)`, dx and dy gray (0.5 when not given) |
| `tile(f, n)` | `(x·nx, y·ny)`, n a whole number 1..4096 or `[nx, ny]` |
| `transform(f, offset: [0, 0], rotate: 0, scale: 1)` | scale a whole number 1..4096: `(sx, sy) = (x·scale, y·scale)`; rotate 0: `(sx, sy)`, 90: `(sy, W − sx)`, 180: `(W − sx, H − sy)`, 270: `(H − sy, sx)` (90 and 270 only on a square tile, `arguments`); plus offset |
| `sample(f, x, y)` | the gray fields x and y |

**Bilinear sampling** of a raster field at (X, Y) on a w × h grid: `gx = X / W · w − 0.5`,
`gy = Y / H · h − 0.5` (implementations may reduce them with `fmod` by w and h first, which changes
nothing), `i0 = floor(gx)`, `j0 = floor(gy)`, `fx = gx − i0`, `fy = gy − j0`; the four
texels at columns `wrap(i0, w)`, `wrap(i0 + 1, w)` and rows `wrap(j0, h)`, `wrap(j0 + 1, h)`;
`top = a + (b − a)·fx`, `bot = c + (d − c)·fx`, `top + (bot − top)·fy`.

### Raster nodes

On the grid; reads wrap around the tile.

- `blur(f, radius)`: a Gaussian with σ = radius / 2, separable: first along x, then along y, each
  rounded per §2. Along x: `σt = σ / dx`, `K = min(ceil(3·σt), 4096)`, weights `w_k = exp(−k² / (2σt²))`
  for k = −K .. K; texel i becomes `Σ w_k · f[wrap(i + k, w)] / Σ w_k`, sums ascending k. Along y
  the same with dy and rows.
- `normal.fromHeight(height, strength: 1)`: `hx = (h[i+1] − h[i−1]) / (2dx)`,
  `hy = (h[j+1] − h[j−1]) / (2dy)` (neighbors wrapping), `n = (−hx·strength, hy·strength, 1)`
  divided by its length: a tangent-space normal, +x along u, +y up in the image (−v), +z out of the
  surface.
- `ao.fromHeight(height, radius: 0.02)`: for the 8 directions (1, 0), (1, 1), (0, 1), (−1, 1),
  (−1, 0), (−1, −1), (0, −1), (1, −1) in order, with `step = sqrt(dxd²·dx² + dyd²·dy²)`: for
  `t = 1, 2, 4, ...` up to 2^20 while `t·step <= radius`, `dz = h[i + dxd·t, j + dyd·t] − h[i, j]`,
  `sn = dz / sqrt(dz² + (t·step)²)`; `best` = the largest sn, at least 0. The result is
  `1 − (Σ best) / 8`.
- `image(path, space: 'srgb')`: an image file ([files.md](files.md); the path is a string literal
  following the path rules, `path` otherwise). Its samples become linear values as its space says,
  each rounded to binary32; the image covers the whole tile, and texel (i, j) takes its RGB by
  bilinear sampling of the image (as above, with the image's own size) at the texel center.
  A color field.

## 6. Parameters

`param name = value, range: [lo, hi]` binds `name` like a `let`. A program using the file may
replace the value with one of the same kind (a number, a switch, or a color); the file is then
evaluated again with it. `range` (numbers only, hi > lo) tells tools the useful span.

## 7. Outputs

`output name: value, ...` names channels; a value is a field, a number or a color.

| channel | components | default | written (8 or 16 bits) |
| --- | --- | --- | --- |
| `baseColor` | 3 (gray allowed) | 0.8 | sRGB: `E(clamp(x, 0, 1))` |
| `normal` | 3 | `normal.fromHeight(height)` when height is output, else (0, 0, 1) | `x · 0.5 + 0.5` |
| `height` | 1 | 0 | `(x − lo) / (hi − lo)` over the graph's height range |
| `roughness` | 1 | 0.5 | x |
| `metallic` | 1 | 0 | x |
| `ao` | 1 | 1 | x |
| `emission` | 3 (gray allowed) | 0 | x |
| `opacity` | 1 | 1 | x |
| `clearcoat`, `clearcoatRoughness`, `anisotropy` | 1 | 0 | x |
| `anisotropyDirection` | 2 | (1, 0) | `x · 0.5 + 0.5` |

A channel with the wrong components is `type`; an unknown name `unknown-option`. Written values
are clamped to 0..1, then `floor(t · (2^bits − 1) + 0.5)`. `E(x) = 12.92x` if `x <= 0.0031308`, else
`1.055 · pow(x, 1 / 2.4) − 0.055`.

## 8. Warnings

`seed`: two generators of one kind (`noise.value`, `noise.perlin`, `noise.fbm`, `noise.cells`,
`noise.white`) with the same seed make correlated patterns.

## 9. Conformance

An engine implementing plobmat 0.1 accepts and rejects files as this chapter says and gives, for
every channel at the reference grid, the binary32 values the reference engine gives. The suite
(`tests/conformance/materials.txt`) pins, per file, the FNV-1a 64 ([output.md](output.md)) of all
channels in the order of §7, each texel's components in order, rows top to bottom, each value's
four bytes little-endian. Image files are resolved relative to the material file.

## Evaluation (informative)

The reference library evaluates node by node: each node whose values are read from a buffer is a
stage, inputs before the node. A continuous source of a space node is computed at the points it
is read (no buffer). Each stage's rows are independent, so a host can spread them over threads
(`plob_mat_stage_begin`, `plob_mat_rows`); buffers no later stage reads are freed.
