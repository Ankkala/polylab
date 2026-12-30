# Operations

This chapter defines every operation of PLOB3D 0.1: its parameters, what it acts on, the errors it
raises, the arithmetic it does, the exact order of the vertices and faces it creates, and the
selection and groups it leaves. The operations and parameters listed here are the whole
vocabulary. Any other operation name, or any other parameter name, is a load error
([syntax.md](syntax.md), [expressions.md](expressions.md)).

The chapter builds on [model.md](model.md) (the mesh, edge order, selection readings, templates,
deletion, how a step runs) and [numerics.md](numerics.md) (binary64 arithmetic, `sind`, `cosd`,
`sincosd`, `acosd`, `atan2d`, `hypot`, `sqrt`, SplitMix64).

## 1. How to read this chapter

**Signatures.** `extrude amount, mode:` lists the positional parameters in order, then the named
ones with a colon. Positional parameters can also be given by name. The parameter table gives
each parameter's type (as named in [expressions.md](expressions.md), "Argument types"), its
default, and the flags **pos** (positional) and **req** (required; a missing one is the load error
`missing-option`). A dash in the default column means "absent", and the text says what absence
does.

**Errors.** "Fails with `code`" means the step stops with an error diagnostic of that code
([model.md](model.md), "Running a step"). Geometry already changed by the failing step is never
observed by later steps, because the run stops. Error checks are listed in the order the
operation makes them. When an operation could fail in two ways, the first check listed wins.

**Selection readings.** As in [model.md](model.md), "Selection, as faces, vertices and edges":

- **SelFaces**: the selection read as faces, ascending.
- **SelVerts**: the selection read as vertices, ascending.
- **SelEdges**: the selection read as edges, in edge order.
- **need faces**: SelFaces. If it is empty the step fails with `selection`.
- **need verts**: SelVerts. If it is empty the step fails with `selection`.
- **count**: the number of selected elements of the current kind (for the edge kind, selected
  pairs).

**Elements.** `P(v)` is the position of vertex v. Corner lists are written `[a, b, c, ...]`,
starting at corner 0. `fv(f, k)` is the vertex at corner k of face f (k taken modulo the corner
count where the text says so). Edges are numbered in edge order ([model.md](model.md), "Derived
structure"), recomputed whenever the text reads them after a change. The faces of an edge are
ascending; "the first face of e" is the lowest. An edge `(a, b)` always has `a < b`.

**New elements.** New vertices and faces are appended, in exactly the order given. "Append face
Q with template t" creates a face with corner list Q whose material, *smooth* and *weighted* flags
and tags are copied from face t; "no template" gives the defaults ([model.md](model.md), "New and
changed elements"). A new face never has UVs unless the text says it copies them. Replacing a
face's corner list keeps its index and attributes and clears its *has-UV* flag, unless the text
says otherwise. "Delete" means the deletion of [model.md](model.md).

**Edge attributes** are entries keyed by vertex pairs. Unless an operation says what it does to
them, it leaves the entries as they are; at the end of the step, entries whose pair is no longer
an edge are dropped ([model.md](model.md), "Running a step"). "OR flags into (a, b)" means: the
entry for the unordered pair gets those flags added, creating it if needed.

**Groups** are what `select.last` reads ([model.md](model.md), "Running a step"). An operation
that isn't listed as exposing groups leaves none (or, for the operations that don't clear groups,
leaves the previous ones).

### 1.1 Arithmetic

Every formula is evaluated as written ([README.md](README.md), "Conventions"): `*` and `/` bind
tighter than `+` and `-`, operators of equal precedence group left to right, and every operation
rounds once to binary64. Integers (counts, indices, loop counters) are exact; where one meets a
binary64 value it is converted exactly first, so `(360 * i) / n` multiplies 360 by the binary64
value of i and divides by the binary64 value of n. Integer arithmetic such as `(i + 1) mod n` is
exact integer arithmetic with a result in `0 .. n-1`. Sums written `Σ` start from +0 and add the
terms in the order stated. `max'(x, c)` means `x > c ? x : c` (so a NaN x gives c).

### 1.2 Vector notation

Points and vectors are triples of binary64. These are the only vector formulas used:

| notation | value |
| --- | --- |
| `a + b`, `a - b` | `(a.x + b.x, a.y + b.y, a.z + b.z)`, resp. with `-` |
| `a * s` | `(a.x * s, a.y * s, a.z * s)` (the scalar is always the right operand) |
| `a ⊙ b` | `(a.x * b.x, a.y * b.y, a.z * b.z)` |
| `-a` | `(-a.x, -a.y, -a.z)` (exact sign flips) |
| `dot(a, b)` | `a.x * b.x + a.y * b.y + a.z * b.z` |
| `cross(a, b)` | `(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x)` |
| `len2(a)`, `len(a)` | `dot(a, a)`, `sqrt(dot(a, a))` |
| `dist(a, b)` | `len(a - b)` |
| `norm(a)` | `l = len(a)`; `(0, 0, 0)` if `l == 0`, else `(a.x / l, a.y / l, a.z / l)` |
| `lerp(a, b, t)` | `a + (b - a) * t`, i.e. `a.x + (b.x - a.x) * t` per component |
| `mid(a, b)` | `((a.x + b.x) * 0.5, (a.y + b.y) * 0.5, (a.z + b.z) * 0.5)` |
| `mean(p0 … pn-1)` | `(Σ pi.x / n, Σ pi.y / n, Σ pi.z / n)`, each sum in index order |
| `a[k]` | component k of a (0 = x, 1 = y, 2 = z); `unit(k, s)` is the vector with component k equal to s and the others +0 |

**Rotation matrix** `rot(k, deg)` for a unit axis k: `(s, c) = sincosd(deg)`, `t = 1 - c`, and

```
row 0:  c + k.x*k.x*t        k.x*k.y*t - k.z*s    k.x*k.z*t + k.y*s
row 1:  k.y*k.x*t + k.z*s    c + k.y*k.y*t        k.y*k.z*t - k.x*s
row 2:  k.z*k.x*t - k.y*s    k.z*k.y*t + k.x*s    c + k.z*k.z*t
```

(`k.x*k.y*t` is `(k.x * k.y) * t`). `M p` is `(m00*p.x + m01*p.y + m02*p.z, …)` row by row. A
matrix product has `(AB)ij = Ai0*B0j + Ai1*B1j + Ai2*B2j`. The **Euler rotation** of a vector of
degrees d is `euler(d) = rot(Z, d.z) (rot(Y, d.y) rot(X, d.x))`, with X, Y, Z the unit axes: it
rotates about X first, then Y, then Z (extrinsic).

The **dominant axis** of a vector N is the one of [output.md](output.md), "Projection": z if
`|N.z| >= |N.x|` and `|N.z| >= |N.y|`, else y if `|N.y| >= |N.x|`, else x.

A **direction** argument is a unit vector: `'+x'`, `'x'` give (1, 0, 0), `'-x'` gives (-1, 0, 0),
and so on, exactly; a vector argument v gives `norm(v)`. An **axis** argument `'x'`, `'y'`, `'z'`
is the index 0, 1, 2.

## 2. Shared procedures

Several operations use the procedures below. Face center, Newell vector, face normal, area,
islands and edge order are defined in [model.md](model.md); triangulation is defined in
[output.md](output.md). `normal(f)` is the face normal, `center(f)` the face center.

### 2.1 Regions

The **regions** of a face list L (ascending) are its components under "shares an edge". They are
numbered in order of their lowest face: take the faces of L in order; each face not yet in a
region starts the next region, which then takes every face of L reachable from it through edges.
A region's faces are listed ascending.

### 2.2 Region boundary

The **boundary** of a face set S, given as a list L of its faces, is a list of directed edges
`(a, b, f)`: for each face f of L in list order, for each corner k in order, the edge from
`fv(f, k)` to `fv(f, k + 1)` is included when no face other than f that uses this edge is in S.

### 2.3 Region normal

The **region normal** of a face list is `norm(N)`, where N is the sum of the faces' Newell vectors
in list order (component by component, starting from +0).

### 2.4 Even normals

The **even normals** of a face list L give a direction `D(v)` for every vertex v used by L:

1. For each face f of L in order, `n_f = normal(f)`; for each corner of f in order, add `n_f` to
   `S(v)` (S starts at (0, 0, 0); a vertex at two corners of a face receives it twice).
2. `D(v) = norm(S(v))`.
3. `m(v)` starts at 1. For each face f of L in order and each corner of f in order:
   `d = dot(D(v), n_f)`; if `d < m(v)`, `m(v) = d`.
4. `D(v) = D(v) * (1 / max'(m(v), 0.25))`.

Vertices not used by L get (0, 0, 0).

### 2.5 Vertex normal

The **vertex normal** of v is `norm(Σ normal(f))` over the faces using v, ascending, each component
summed separately from +0.

### 2.6 Chains from edges

Given a list of vertex pairs, the **chains** are its connected paths:

1. If a vertex is an end of more than two of the pairs, there is a **branch** and the procedure
   fails (each operation names its error).
2. Every vertex has one or two incident pairs. A chain is **open** when its ends have one, and
   **closed** (a loop) otherwise.
3. Open chains come first: for each vertex with one incident pair, in ascending vertex order, that
   hasn't been used yet, walk from it to the other end. So each open chain starts at its
   lower-indexed end.
4. Then closed chains: for each vertex with two incident pairs, in ascending vertex order, whose
   pairs aren't both used, walk the loop starting there, first along the pair whose other vertex
   has the lower index. The walk ends when it returns to the start, which is not repeated.

A chain is its list of vertices in walk order.

### 2.7 Insert vertices into an edge

**InsertVerts(a, b, V)** inserts the vertices `V = [v0, …, vn-1]` (n ≥ 1, ordered from a toward b,
v_i at `lerp(P(a), P(b), t_i)`) into the edge a–b:

1. Let F be the edge attribute flags of (a, b).
2. For each face, ascending, find the first corner k with `{fv(f, k), fv(f, k + 1)} = {a, b}`. If
   there is one, the face's corner list becomes the old list with V inserted after corner k: in
   the order v0 … vn-1 if `fv(f, k) = a`, else reversed. The face keeps its index, its attributes
   and its mapping: if it has UVs, each corner keeps its own and the corner at v_i gets
   `lerp(uv_a, uv_b, t_i)`, with uv_a and uv_b the face's at a and b (so do its UVs in every other
   layer it has, and its colors). Its picture stays where it was.
3. The first loose edge equal to (a, b) becomes `(min(a, v0), max(a, v0))` in place, and the
   loose edges `v0–v1, …, vn-1–b` are appended in that order (each skipped if an equal loose edge
   already exists).
4. If F is not empty: remove all flags of (a, b), then OR F into `(a, v0)`, `(v0, v1)`, …,
   `(vn-1, b)`.

### 2.8 Split a face

**SplitFace(f, ka, kb)** splits face f (n corners) along the diagonal between its corners ka and
kb. The new face, corners `kb, kb+1, …, ka` (indices mod n), is appended with template f. Then
f's corner list becomes corners `ka, ka+1, …, kb`. If f has UVs, both faces keep those of their
corners, and *has-UV*.

**SplitFaceBy(f, ka, kb, M, Q)** does the same by way of the vertices M = [m0, …, mn-1] inside the
face, in order from corner ka to kb; Q is the face whose picture f has. If kb < ka, ka and kb swap and M is reversed first. The new
face is the corners `kb, kb+1, …, ka` and then M; f becomes the corners `ka, ka+1, …, kb` and then M
reversed. If f has UVs, its layers and its colors at m_i are those of Q's triangulation
([output.md](output.md)) there: of its triangle (a, b, c) with the smallest `tridist2(P(m_i), …)` (2.18;
the first of equals), with `n = cross(b - a, c - a)`, `l2 = len2(n)`,
`wb = dot(cross(a - c, p - c), n) / l2` and `wc = dot(cross(b - a, p - a), n) / l2`:
`uv_a + (uv_b - uv_a) * wb + (uv_c - uv_a) * wc`. With M empty it is SplitFace.

### 2.9 Merge vertices

**Merge(T)** takes a target for every vertex, with `T(T(v)) = T(v)`, and replaces each vertex by
its target:

1. Edge attributes: take the current entries in `(a, b)` order and clear the table; for each entry,
   if `T(a) ≠ T(b)`, OR its flags into `(T(a), T(b))`.
2. For each face, ascending: map its corners through T, dropping a corner equal to the previous
   kept one; then, while more than one corner is kept and the last equals the first, drop the
   last. If no corner's vertex changed, the face is left as it was. Otherwise: fewer than 3
   corners left: the face is deleted; exactly as many corners as before: the mapped list is
   written in place; else the corner list is replaced. Either way each kept corner keeps its UVs,
   and the face its *has-UV*.
3. Each loose edge is mapped through T and stored with the lower vertex first; a loose edge whose
   ends map to the same vertex is deleted. Duplicates are kept.
4. When the selection kind is *vert*, every selected v with `T(v) ≠ v` makes `T(v)` selected.
5. Every vertex with `T(v) ≠ v` is deleted, together with the faces and loose edges marked above,
   as one deletion.

### 2.10 Clean loose edges

**CleanLoose**: in array order, a loose edge is removed if it is also an edge of some face, if
it joins a vertex to itself, or if it equals a loose edge kept earlier in this pass (the first
stays). The others keep their order.

### 2.11 Drop unused vertices

**DropUnusedIn(C)**, for a set C of candidate vertices: every vertex of C used by no face corner
and no loose edge is deleted, in one deletion. Other unused vertices stay.

### 2.12 Reverse a face

**Reverse(f)** reverses the winding of f and keeps corner 0 first: for every k with `1 ≤ k < n-k`
the corners k and n-k swap, and so do their UV pairs. *has-UV* is unchanged.

**StartAt(f, k)** makes corner k of face f its first: corner j of the face becomes the old corner
`(k + j) mod n`, with its UVs (of every layer) and color. Nothing else of the face changes.

### 2.13 Copy faces

**CopyFaces(L, M, flip)** copies the faces of list L through a vertex map M. For each face f of L
in order (n corners): the corner list is `M(fv(f, j(k)))` for `k = 0 … n-1`, with `j(k) = k`, or
`j(k) = (n - k) mod n` when flip is set; append it with template f. If f has UVs, the new face
gets f's UV pair of corner `j(k)` at corner k, and *has-UV*.

### 2.14 Copy edge attributes

**CopyAttrs(M, N)** takes the edge attribute entries as they are before the procedure starts, in
`(a, b)` order. For each entry with `a < N` and `b < N`, `M(a)` and `M(b)` both defined, and not
both `M(a) = a` and `M(b) = b`: OR its flags into `(M(a), M(b))`.

### 2.15 Pivot points

For an ascending vertex list V:

- **median**: `mean` of the positions in list order (the origin if V is empty);
- **bounds**: `lo = hi = P(V[0])`; for each later vertex, per component, `lo` takes the value if
  it is smaller (`<`) and `hi` if larger (`>`); the result is `mid(lo, hi)` (the origin if V is
  empty);
- **origin**: (0, 0, 0); **cursor**: the cursor.

### 2.16 Coons patch grid

A **Coons grid** fills a k × l grid G whose border entries `G(i, 0)`, `G(i, l)` (i = 0 … k),
`G(0, j)`, `G(k, j)` (j = 0 … l) are existing vertices:

1. Interior vertices, for i = 1 … k-1 (outer loop) and j = 1 … l-1 (inner loop): with
   `u = i / k`, `v = j / l`,
   ```
   p = P(G(i,0)) * (1 - v)
   p = p + P(G(i,l)) * v
   p = p + P(G(0,j)) * (1 - u)
   p = p + P(G(k,j)) * u
   p = p - P(G(0,0)) * ((1 - u) * (1 - v))
   p = p - P(G(k,0)) * (u * (1 - v))
   p = p - P(G(0,l)) * ((1 - u) * v)
   p = p - P(G(k,l)) * (u * v)
   ```
   append vertex p as `G(i, j)`.
2. Faces, for i = 0 … k-1 (outer) and j = 0 … l-1 (inner):
   `[G(i,j), G(i+1,j), G(i+1,j+1), G(i,j+1)]`, with the template the operation names.

### 2.17 Quad ring

**Ring(e0)** walks the strip of quads across edge e0 = (a0, b0). A ring is a list of oriented
edges `(A_i, B_i)`, a list of faces, and a *closed* flag; face i lies between ring edges i and
i + 1, and `A_i–A_{i+1}` and `B_i–B_{i+1}` are face edges.

**Walk(A, B, f)** from the edge A–B into face f, appending to an edge list E and a face list Fs:

1. Stop if f is none, isn't a quad, or has no corner k with `{fv(f,k), fv(f,k+1)} = {A, B}`.
2. At the first such corner k: if `fv(f,k) = A`, then `A' = fv(f,k+3)`, `B' = fv(f,k+2)`; else
   `A' = fv(f,k+2)`, `B' = fv(f,k+3)` (indices mod 4).
3. Append f to Fs. If the edge A'–B' is e0, the ring is closed: stop.
4. Append (A', B') to E. Continue from (A', B') into the other face of edge A'–B' if that edge has
   exactly two faces, else stop. (The walk also stops once E holds more entries than the mesh has
   edges plus one.)

Ring(e0): E = [(a0, b0)], Fs = []; Walk(a0, b0, first face of e0, or none). If closed, or e0 has
no second face (it has other than two faces), that is the ring. Otherwise Walk(a0, b0, second
face of e0) into fresh lists E2, Fs2. If both are empty the ring is (E, Fs). Else the ring's edges
are E2 reversed followed by E, and its faces are Fs2 reversed (one face per entry of E2) followed
by Fs.

### 2.18 Distances and nearest

- `segdist2(p, a, b)`: `ab = b - a`, `l2 = len2(ab)`. If `l2 == 0`: `len2(p - a)`. Else
  `t = dot(p - a, ab) / l2`, clamped (`t < 0` → 0, `t > 1` → 1), and the result is
  `len2(p - lerp(a, b, t))`.
- `tridist2(p, a, b, c)`: `n = cross(b - a, c - a)`, `nl2 = len2(n)`. If `nl2 > 1e-12 * len2(b - a) * len2(c - a)`, with
  `s0 = dot(cross(b - a, p - a), n)`, `s1 = dot(cross(c - b, p - b), n)`,
  `s2 = dot(cross(a - c, p - c), n)`: if all three are `>= 0`, the result is `d * d / nl2` with
  `d = dot(p - a, n)`. Otherwise (or if its corners are in a row): `d0 = segdist2(p, a, b)`,
  `d1 = segdist2(p, b, c)`, `d2 = segdist2(p, c, a)`; `d = d0 < d1 ? d0 : d1`; result
  `d < d2 ? d : d2`.
- `facedist2(p, f)`: the minimum of `tridist2` over the triangles of f's triangulation
  ([output.md](output.md)) in order, replacing the running minimum only when strictly smaller; for
  a face with no triangles, `len2(p - center(f))`.
- `vertdist2(p, v) = len2(p - P(v))`; `edgedist2(p, e) = segdist2(p, P(a), P(b))` for e = (a, b).

**Nearest(points, candidates)**: for each point in list order, the candidate (in ascending index,
or edge order) with the smallest squared distance, the first one winning ties (only a strictly
smaller distance replaces the current best), is added to the result set.

**NearestAll(points, candidates)**: for each point in list order, with `best` the smallest squared
distance of a candidate, every candidate with squared distance `d <= best * (1 + 1e-9) + 1e-12`
is added to the result set: elements at the same place (both sides of a card, a part laid on
another) are all picked.

### 2.19 Touched parts

The **touched parts** are the islands containing at least one vertex of SelVerts. The faces of the
touched parts are the faces, ascending, whose corner 0 lies in a touched part.

### 2.20 Lattice

`lattice(size, i, n) = size * ((2i - n) / (2n))`: the integers `2i - n` and `2n` are converted to
binary64 and divided (one rounding), then multiplied by size. The ends are exactly `±size / 2`,
the middle (even n) exactly 0, and `lattice(size, n - i, n) = -lattice(size, i, n)`.

### 2.21 Loop orientation

**LoopReversed(c0 … c(n-1))** decides whether a new face on a closed loop runs it backwards: if
the edge `c0–c1` has exactly one face, true when that face runs `c0 → c1` (the new face must run
opposite to it); otherwise, with N the Newell vector of the loop's positions in chain order, true
when N's component on its dominant axis (1.2) is negative.

### 2.22 Mirror twins

The **mirror twin** of a vertex v across the plane `a = c`: the **candidates** are the vertices
within 1e-6 (each coordinate) of the point `P(v)` with coordinate a replaced by
`c + (c - P(v).a)`. The **mirror island** of an island I (model.md): of the islands other than I
that hold a candidate of every vertex of I, the lowest-numbered one holding a face that mirrors
I's lowest-index face f (as many corners as f, each corner of f with a candidate among them, and a
normal whose dot product with f's normal, coordinate a negated, is positive), else the
lowest-numbered of them; none if there are none. An island is **its own mirror image** when it
holds a candidate of every vertex of it. The twin is the lowest-index candidate in v's island when
that island is its own mirror image; else the lowest-index candidate in the mirror island of v's
island, else in v's island; else the lowest-index candidate; else v has none. (Parts modeled
separately often touch, leaving coincident vertices of different parts: a part that is its own
mirror image keeps its twins in itself, and a part that isn't pairs with its mirrored copy rather
than with a third part it touches, even at the vertices where the two meet on the plane; the face's
direction pairs a two-sided plate's underside with the mirrored plate's underside, at the same
place as the mirrored plate.) A vertex that is its own twin lies on the plane.

### 2.23 Mirror face

The **mirror face** of face f (with mirror twins across a plane, 2.22): none if a corner's vertex
has no twin; otherwise the first face, ascending, among the faces using the twin of f's first
corner, that has f's corner count and uses the twin of every corner of f; none if there is no
such face. It is f itself when f is symmetric across the plane (every corner's twin is a corner
of f), as a face lying in the plane or spanning it.

## 3. Settings and meta

These operations don't touch the mesh or the selection.

### expect

`expect closed:, maxTris:, apart:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| closed | boolean | – | |
| maxTris | whole number | – | |
| apart | list of [tag, tag] pairs | – | |

Each given parameter updates the expectations that the final checks of
[validation.md](validation.md) use; absent ones keep their value. `closed` sets the expectation
`closed` (initially false). `maxTris` sets the triangle budget (initially none; a negative value
means none). `apart` appends its pairs, in order, to the list of tag pairs whose faces must not
cross (the `clash` check of [validation.md](validation.md), "Final checks" and "Crossing
triangles"); an empty list appends nothing. The list holds at most 64 pairs over the whole file:
a pair beyond that fails with `arguments`.

### allow

`allow codes`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| codes | strings | | pos, req |

Appends each code, in order, to the allowed codes: from the next diagnostic on, a warning with one
of these codes is reported as info ([validation.md](validation.md)). At most 32 codes over the
whole file; one more fails with `arguments`.

### object

`object name, from:, export:, import:, at:, rotate:, scale:, prefix:, params:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |
| from | string (object name) | – | |
| export | boolean | true (for a new object) | |
| import | path (a model, optionally `#object`) | – | |
| at | [x, y, z] | (0, 0, 0) | |
| rotate | [x, y, z] (degrees) | (0, 0, 0) | |
| scale | number or [x, y, z] | 1 | |
| prefix | string | `''` | |
| params | record | – | |

Makes the object `name` current (model.md, Objects), creating it if it doesn't exist: a new
object is appended to the object list, empty, or with a copy of the mesh of `from` (which must
exist: `unknown-object`; and then `name` must be new: `redefined`). The copy includes UVs,
attributes and the source's selection. `export` sets whether the object is part of exported
geometry; for an existing object it must not differ from its current setting (`redefined`).
The previous object keeps its mesh and selection; the groups are cleared (as by every step that
isn't a selection or attribute step or `symmetry`).

**Import.** With `import:`, the new object (`redefined` if `name` exists; `arguments` with
`from`) gets a copy of another model's geometry, like Blender's *Append*. `at`, `rotate`,
`scale`, `prefix` and `params` need `import` (`arguments`).

1. The model is run (**Referenced models**, below) with `params`.
2. Its exported objects in order, or the one named after `#` (`unknown-object` if it has none of
   that name, `arguments` if it isn't exported), are appended to the new object's mesh, each
   under the **placement** `P = [R·diag(s) at]`: `R` the rotation of `rotate` (X, then Y, then Z,
   as for primitives), `s` the scale (`arguments` if a component is 0). A point p becomes
   `P·p`, computed row by row as `P_i0·x + P_i1·y + P_i2·z + P_i3`. An instance in the model is
   appended as its own model's geometry under `P·M` (recursively). Per object, vertices are
   appended in order, then faces in order, with their corners (reversed, keeping the first, when
   the determinant of the 3x3 part is negative), UVs, flags and tags (by name), then loose edges
   and edge attributes.
3. Its materials and textures come along by name, with `prefix` put in front of the names of
   defined materials and of textures. A material or texture already here under that name must
   have the same definition (`redefined` otherwise). A texture keeps its **origin**, the model
   that declared it: its file is relative to that model, and a bake target stays that model's
   (marked baked, so this file can't bake into it). A material file likewise.
4. The markers of the copied objects are added to the new object: position `P·at`, direction
   `norm(A·dir)` with A the 3x3 part, and its properties as they are (`redefined` if the object
   already has a marker of the name).
   A marker of a model placed by an instance within it is named `instance.marker`.
5. The copied faces are selected. Imports and their materials are part of the result like any
   geometry: the result hash covers the copy, not the reference.

### instance

`instance name, of:, at:, rotate:, scale:, params:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |
| of | path (a model) | | req |
| at | [x, y, z] | (0, 0, 0) | |
| rotate | [x, y, z] (degrees) | (0, 0, 0) | |
| scale | number or [x, y, z] | 1 | |
| params | record | – | |

Places a model by reference, like Blender's *Link* or a Godot scene instance: appends an object
of kind *instance* (`redefined` if `name` exists) whose transform is the placement `P` (as for
`object ..., import:`), referring to the model `of` with `params`, which is run (**Referenced
models**). The instance becomes current. Its geometry is the model's exported objects under its
transform; it can be moved, rotated and scaled, but not edited.

**On an instance**, only these operations run: `object`, `instance`, `marker`, `cursorTo`,
`material.define`, `material.import`, `texture`, `symmetry`, `seed`, `expect`, `allow`, `select.none`, and
`move`, `rotate`, `scale`, `moveTo`, which change the transform instead of vertices: the new
transform is `T·M` with T the operation's transform about its pivot. Every other operation fails
with `instance`. The pivots: `'origin'`, `'cursor'`, a point, `'median'` (the default: the
instance's own origin, the translation t) and `'bounds'` (the center of the box around the model's
exported vertices under M); `'individual'`, `falloff` and `near` fail (`instance`).

- move: `t = t + offset`, component by component.
- moveTo: `t = t + (target − pivot)`.
- scale by s about q: row i of A times s_i, and `t_i = q_i + s_i·(t_i − q_i)`.
- rotate by R (from the arguments as for vertices) about q: `T = [R q − R·q]` (each `(R·q)_i`
  as `R_i0·q_x + R_i1·q_y + R_i2·q_z`), and the new transform is `T·M`, each entry
  `Σ_k T_ik·M_kj` for k = 0, 1, 2 in order (plus `T_i3` in the last column).

**Referenced models.** A model a step names (`import`, `of`) is resolved from this file
([files.md](files.md)), loaded with the params (as the record gives them; values the file has no
`param` for, or of another kind, are its errors), and run to its end. It must declare this run's
model version (`version`), and must run without errors: its first error fails the step with
`reference`, the message giving the model, line, code and message. A model that leads back to
one being run fails with `cycle`; more than 16 levels, `depth`. Within a run, each file and set
of params runs once: every import and instance of it shares the result.

### texture

`texture name, file:, size:, tile:, space:, key:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |
| file | path ([files.md](files.md)) | – | |
| size | [w, h] | – (0 × 0) | |
| tile | number or [w, h] (meters) | 1 | |
| space | one of `'srgb' \| 'linear'` | `'srgb'` | |
| key | whole number | – (none) | |

Declares a texture (model.md, Textures). `name` must be new (`redefined`). `file` is a path
relative to the model file, a string literal, kept as written ([files.md](files.md)); running the
model never reads it. A texture without `file` is produced by a bake of this file. `space` says
what the image's samples mean ([files.md](files.md), Color spaces). `key` names a palette index
that is transparent (0..255, `arguments` otherwise; only with `file`, `arguments` otherwise). `size` is in whole pixels, 1..16384 per axis
(`arguments`). `tile` is the size in meters one repeat of the texture covers in world-space UV
projections; a number means the same for both; both must be greater than 0 (`arguments`).

### seed

`seed value`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| value | whole number | | pos, req |

Sets the seed to value as a 64-bit two's-complement integer (so -1 is `2^64 - 1`). Only
`randomize` reads it.

### symmetry

`symmetry axis, at:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | one of `'x' \| 'y' \| 'z' \| 'none'` | | pos, req |
| at | number | 0 | |

Turns **mirror editing** on across the plane `axis = at`, or off with `'none'` (model.md,
State). While it is on, the transforms that follow are mirrored (6.2). It changes nothing by
itself, isn't part of the result, and doesn't clear the groups. Tools show the plane while it is
on.

### marker

`marker name, at:, dir:, props:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |
| at | point or cursor | | req |
| dir | direction | (0, 0, 0) | |
| props | record | – | |

Fails with `redefined` if the current object has a marker with this name. Otherwise appends a
marker belonging to the current object: its position is `at` (the current cursor for
`'cursor'`), its direction the unit vector of `dir`, or (0, 0, 0) when absent.

`props` are the marker's **properties**, data for whoever uses the model (what an emitter emits, which
light hangs there), like Blender's custom properties and glTF's `extras`: PLOB3D carries them and gives
them no meaning. A property is a number, a boolean, a string, or a list or record of such values,
nested as needed. A record keeps its entries in strcmp order of their names. Fails with `arguments` if
a value is something else (a function), if lists and records nest more than 16 deep (the `props`
record is the first), or if there are more than 4096 values in all, each list, each record and each of
their items counted wherever it appears. A property's numbers are taken as they are: placing or
scaling an imported marker doesn't change them.

### cursorTo

`cursorTo point`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| point | [x, y, z] | | pos, req |

Sets the cursor to point.

### cursorToSelected

`cursorToSelected pivot:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| pivot | one of `'median' \| 'bounds'` | `'median'` | |

need verts; the cursor becomes the pivot point (2.15) of SelVerts.

## 4. Primitives

### 4.1 Common rules

Every primitive builds new geometry around the local origin, then places it:

1. **Local frame.** Vertices are created with local coordinates (x, y, z). For primitives with an
   `axis` parameter (default `'z'`), each vertex is mapped as it is created: `'z'` keeps
   (x, y, z), `'x'` gives (z, x, y), `'y'` gives (y, z, x). So local +Z becomes the axis. (Plane,
   grid, cube and quad sphere have no `axis`.)
2. **Placement**, after all vertices and faces exist: if `rotate` is given, every new vertex p
   becomes `euler(rotate) p` (1.2); then every new vertex p becomes `p + at` (at defaults to
   (0, 0, 0)).
3. **Tag**: if `tag` is given, the tag is created if new, and every new face gets it.
4. **Material**: if `material` is given, it is looked up by name and appended to the material table
   if new, as by `material`, and every new face gets it. Otherwise they have `'default'`.
5. **Selection**: the new faces, face kind. (`add.circle` without fill selects its edges
   instead.) Primitives expose no groups.

| parameter | type | default | flags |
| --- | --- | --- | --- |
| at | [x, y, z] | (0, 0, 0) | |
| rotate | [x, y, z] (Euler degrees) | – | |
| tag | string | – | |
| material | string | – | |

The round primitives (cylinder, cone, circle, UV sphere, torus) also take:

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | axis | `'z'` | |
| spin | number (degrees) | 0 | |

**Ring(n, r, z)** appends n vertices: for i = 0 … n-1, `(s, c) = sincosd(spin + (360 * i) / n)`
and the vertex is `(r * c, r * s, z)`, axis-mapped. `spin` is the operation's `spin` argument.

**Range checks** fail with `arguments`. "n in a..b" means an integer check `a ≤ n ≤ b`; "x > 0"
fails for any x that is not greater than 0.

### 4.2 Caps

**Cap(kind, r0, n, top, c)** closes the ring of vertices `r0 … r0+n-1`, which runs
counter-clockwise about the local +Z (of a loft, seen from the end it goes to). A top cap faces +Z, a bottom cap
-Z. Let
`order[i] = r0 + i` for a top cap and `r0 + (n - i) mod n` for a bottom cap (reversed, keeping
the first vertex first). Faces have no template.

- `none`: nothing.
- `ngon`: one face `[order[0], …, order[n-1]]`.
- `fan`: for i = 0 … n-1, the triangle `[c, order[i], order[(i+1) mod n]]`, where c is the center
  vertex the primitive created.
- `quads`: fails with `arguments` if n is odd. For i = 0 … n/2 - 2: `q0 = r0 + i`,
  `q1 = r0 + i + 1`, `q2 = r0 + n - 2 - i`, `q3 = r0 + (n - 1 - i) mod n`; the face is
  `[q0, q1, q2, q3]` for a top cap and `[q3, q2, q1, q0]` for a bottom cap.
- `grid`: fails with `arguments` unless n is divisible by 4. With `k = n / 4`, a k × k Coons grid
  (2.16) with border `G(i, 0) = order[i]`, `G(i, k) = order[3k - i]` (i = 0 … k),
  `G(k, j) = order[k + j]`, `G(0, j) = order[(4k - j) mod n]` (j = 0 … k). Interior vertices are
  computed from the positions already created (already axis-mapped) and are not mapped again.

### add.plane

`add.plane size:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| size | number or [x, y] | 1 | |

A number s means (s, s). Fails with `arguments` unless both sizes are > 0. With `(sx, sy)`:
vertices `(-sx/2, -sy/2, 0)`, `(sx/2, -sy/2, 0)`, `(sx/2, sy/2, 0)`, `(-sx/2, sy/2, 0)`; face
`[v0, v0+1, v0+2, v0+3]` (v0 the first new vertex). Facing +Z.

### add.face

`add.face corners, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| corners | list of points | | pos, req |

One face through the given points, in order, facing the side they run counter-clockwise seen from (as
placing vertices and pressing F makes a face in Blender): for cards and plates whose corners are
known. Fails with `arguments` for fewer than 3 or more than 1000 points. Vertices: the points in
order; face `[v0, v0+1, …, v0+n-1]`.

### add.faces

`add.faces faces, at:, rotate:, tag:, material:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| faces | list of faces (lists of points) | | pos, req |

A face for each list of points, in order, each made as `add.face` makes one, with vertices of its own
(`weld` joins them where they meet): for faces computed with `map`, such as the sides between two rings
of corners, `add.faces map(range(8), k => [low[k], low[(k + 1) % 8], high[(k + 1) % 8], high[k]])`.
Fails with `arguments` if one has fewer than 3 or more than 1000 points.

### add.loft

`add.loft outlines, closed:, cap:, capStart:, capEnd:, at:, rotate:, tag:, material:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| outlines | list of outlines (lists of points) | | pos, req |
| closed | boolean | true | |
| cap | cap kind | `'none'` | |
| capStart, capEnd | cap kind | value of cap | |

A surface through outlines, one after the other, as other modelers' *loft* makes: a tower's walls from the
ground up, a tube, a hull through its cross-sections. Each outline has the same number n of points, the
k-th of one joined to the k-th of the next; an outline of one point is a **tip** the surface closes to, at
an end (a pointed roof) or between two. Fails with `arguments` for fewer than 2 outlines, for outlines of
different lengths, for two tips in a row, and unless n ≥ 3, or n ≥ 2 with closed false.

Vertices: the points of every outline in order. Faces, for each outline and the next in order, and each
k = 0 … n-1 (n-2 with closed false), k' = (k + 1) mod n: with a the vertices of the outline, b those of
the next, `[a_k, a_k', b_k', b_k]`; to a tip b `[a_k, a_k', b]`; from a tip a `[a, b_k', b_k]`. They face
outward when the outlines run counter-clockwise seen from the end the surface goes to: an outline drawn
counter-clockwise seen from above, then higher ones, are an extrusion's sides, in the same order.

The ends are open unless they are capped, the first outline's by capStart and the last one's by capEnd (4.2):
an end that is a tip gets no cap. Fails with `arguments` for a cap other than `'none'` with closed false. For
each end with a `fan` cap, start first, the center vertex `mean(…)` of its outline's points is appended after
the outlines' vertices. After the faces above, Cap(capStart, the first outline's first vertex, n, bottom) and
then Cap(capEnd, the last outline's first vertex, n, top) add theirs, both facing out.

### add.grid

`add.grid size:, divisions:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| size | number or [x, y] | 1 | |
| divisions | whole number or [nx, ny] | 4 | |

Fails with `arguments` if nx or ny exceeds 1000, then unless both sizes are > 0. Vertices: for
j = 0 … ny (outer), i = 0 … nx (inner): `(lattice(sx, i, nx), lattice(sy, j, ny), 0)`. Faces: for
j = 0 … ny-1 (outer), i = 0 … nx-1 (inner), with `p = v0 + j(nx+1) + i`:
`[p, p+1, p+nx+2, p+nx+1]`.

### add.cube

`add.cube size:, divisions:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| size | number or [x, y, z] | 1 | |
| divisions | whole number or [nx, ny, nz] | 1 | |

Fails with `arguments` unless all sizes are > 0, then if a division count exceeds 500.

**Vertices**: the surface points of the lattice, for k = 0 … nz (outer), j = 0 … ny, i = 0 … nx
(inner), skipping points with `0 < i < nx`, `0 < j < ny` and `0 < k < nz` all true. The point
(i, j, k) is `(lattice(sx, i, nx), lattice(sy, j, ny), lattice(sz, k, nz))`.

**Faces**, side by side in the order -x, +x, -y, +y, -z, +z: for the axis a = 0, 1, 2 and the side
0 (negative) then 1 (positive), let `u = (a + 1) mod 3`, `w = (a + 2) mod 3`. For iw = 0 … n_w - 1
(outer) and iu = 0 … n_u - 1 (inner), the quad has 4 corners t = 0 … 3. Corner t is the lattice
point with index `n_a` (positive side) or 0 (negative side) on axis a, `iu + du[s]` on axis u and
`iw + dw[s]` on axis w, where `du = (0, 1, 1, 0)`, `dw = (0, 0, 1, 1)`, and `s = t` on the
positive side, `s = (4 - t) mod 4` on the negative side.

### add.cylinder

`add.cylinder segments:, radius:, depth:, rings:, cap:, capTop:, capBottom:, axis:, spin:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| segments | whole number | 16 | |
| radius | number | 0.5 | |
| depth | number | 1 | |
| rings | whole number | 1 | |
| cap | one of `'ngon' \| 'fan' \| 'quads' \| 'grid' \| 'none'` | `'ngon'` | |
| capTop, capBottom | same as cap | the value of `cap` | |

Checks, in order: segments n in 3..1024, rings in 1..1000, radius > 0, depth d > 0 (`arguments`).

1. Rings: for k = 0 … rings, Ring(n, radius, lattice(d, k, rings)).
2. If capBottom is `fan`: append the vertex (0, 0, -d/2) (center cb). If capTop is `fan`: append
   (0, 0, d/2) (center ct). Both axis-mapped.
3. Sides: for k = 0 … rings-1 (outer), i = 0 … n-1 (inner), with `p = v0 + k n`:
   `[p+i, p+(i+1) mod n, p+n+(i+1) mod n, p+n+i]`.
4. Cap(capBottom, v0, n, bottom, cb), then Cap(capTop, v0 + rings·n, n, top, ct).

### add.cone

`add.cone segments:, radius:, radiusTop:, depth:, cap:, axis:, spin:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| segments | whole number | 16 | |
| radius | number | 0.5 | |
| radiusTop | number | 0 | |
| depth | number | 1 | |
| cap | one of `'ngon' \| 'fan' \| 'quads' \| 'grid' \| 'none'` | `'ngon'` | |

Checks: segments n in 3..1024, radius > 0, depth d > 0, then radiusTop < 0 fails (`arguments`).

Ring(n, radius, -d/2). Then:

- **radiusTop > 0** (frustum): Ring(n, radiusTop, d/2); if cap is `fan`, append the bottom
  center (0, 0, -d/2) (cb), then the top center (0, 0, d/2) (ct). Sides for i = 0 … n-1:
  `[v0+i, v0+(i+1) mod n, v0+n+(i+1) mod n, v0+n+i]`. Then Cap(cap, v0, n, bottom, cb) and
  Cap(cap, v0+n, n, top, ct).
- **radiusTop = 0** (cone): append the apex (0, 0, d/2), then, if cap is `fan`, the center
  (0, 0, -d/2). Sides for i = 0 … n-1: `[v0+i, v0+(i+1) mod n, apex]`. Then Cap(cap, v0, n,
  bottom, center).

### add.circle

`add.circle segments:, radius:, fill:, axis:, spin:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| segments | whole number | 16 | |
| radius | number | 0.5 | |
| fill | one of `'ngon' \| 'fan' \| 'quads' \| 'grid' \| 'none'` | `'none'` | |

Checks: segments n in 3..1024, radius > 0 (`arguments`). Ring(n, radius, 0). If fill is `fan`,
append the center (0, 0, 0).

- fill `none`: for i = 0 … n-1, append the loose edge `v0+i – v0+(i+1) mod n` (skipped if an equal
  loose edge exists). After placement the selection becomes these n edges (edge kind). The tag,
  if given, is created but no face carries it.
- otherwise: Cap(fill, v0, n, top, center); the selection is the new faces.

### add.uvSphere

`add.uvSphere segments:, rings:, radius:, axis:, spin:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| segments | whole number | 16 | |
| rings | whole number | 8 | |
| radius | number | 0.5 | |

Checks: segments n in 3..1024, rings in 2..1024, radius r > 0 (`arguments`).

1. Append the bottom pole (0, 0, -r).
2. For k = 1 … rings-1: `(s, c) = sincosd(-90 + (180 * k) / rings)`; Ring(n, r * c, r * s).
   Let `first` be the first ring vertex.
3. Append the top pole (0, 0, r).
4. Faces: for i = 0 … n-1, `[bot, first+(i+1) mod n, first+i]`; for k = 0 … rings-3 (outer),
   i = 0 … n-1 (inner), with `p = first + k n`, `[p+i, p+(i+1) mod n, p+n+(i+1) mod n, p+n+i]`;
   with `last = first + (rings-2) n`, for i = 0 … n-1, `[top, last+i, last+(i+1) mod n]`.

### add.quadSphere

`add.quadSphere divisions:, radius:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| divisions | whole number | 4 | |
| radius | number | 0.5 | |

Checks: divisions n in 1..256, radius r > 0 (`arguments`). Exactly the vertices and faces of
`add.cube` with `divisions: n` (same order), except that lattice point (i, j, k) is
`norm((lattice(2, i, n), lattice(2, j, n), lattice(2, k, n))) * r`.

### add.torus

`add.torus radius:, minorRadius:, segments:, minorSegments:, axis:, spin:, at:, rotate:, tag:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| radius | number | 0.5 | |
| minorRadius | number | 0.125 | |
| segments | whole number | 16 | |
| minorSegments | whole number | 8 | |

Checks: radius R > 0, minorRadius r > 0, segments n in 3..1024, minorSegments m in 3..1024, then
`r >= R` fails (`arguments`).

Vertices: for i = 0 … n-1 (outer), `(st, ct) = sincosd(spin + (360 * i) / n)`; for j = 0 … m-1 (inner),
`(sp, cp) = sincosd((360 * j) / m)`, `w = R + r * cp`, vertex `(w * ct, w * st, r * sp)`. Faces:
for i = 0 … n-1 (outer), j = 0 … m-1 (inner), with `i1 = (i+1) mod n`, `j1 = (j+1) mod m`:
`[v0+i m+j, v0+i1 m+j, v0+i1 m+j1, v0+i m+j1]`.

## 5. Selection

Selection operations change only the selection. They don't clear the groups ([model.md](model.md),
"Running a step") and expose none. Edges are the edges of the mesh in edge order, loose edges
included; an edge selection is stored as vertex pairs.

### 5.1 Queries and combining

The query operations (`select.faces`, `select.edges`, `select.verts`, `select.tagged`,
`select.last`, `select.loop`, `select.ring`) compute a **hit set** H of elements of one kind and
then **commit** it with these parameters:

| parameter | type | default | flags |
| --- | --- | --- | --- |
| add | boolean | false | |
| sub | boolean | false | |
| and | boolean | false | |
| expect | whole number | – | |
| allowEmpty | boolean | false | |

(`select.loop` and `select.ring` have only `add` and `expect`.)

**Commit(kind, H)**:

1. If more than one of add, sub, and is true: fails with `arguments`.
2. Let C be the current selection read as `kind` (SelFaces, SelVerts or SelEdges). add: `H = H ∪ C`;
   sub: `H = C \ H`; and: `H = C ∩ H`.
3. If `expect` is given and |H| differs: fails with `expect`. The diagnostic lists the elements of
   H (edges as vertex pairs), and H becomes the selection (for display only, since the run stops).
4. If H is empty and neither allowEmpty nor sub is true: fails with `empty-selection`.
5. The selection becomes H, with this kind.

**Filters** of the query operations are applied in the order listed; an element that fails one is
not tested further. Then `where`, then `near`:

- `where`: the predicate ([expressions.md](expressions.md), "Predicates and element views") is
  called for each remaining candidate in ascending order (edge order for edges), and keeps it when
  it returns true. An error in the predicate fails the step with the predicate's error code.
- `near` (points): the remaining candidates are replaced by NearestAll(points, candidates) (2.18),
  with `facedist2`, `edgedist2` or `vertdist2`. With no candidate left, a point adds nothing.

### select.faces

`select.faces normal, tol:, where:, tag:, material:, sides:, near:, add:, sub:, and:, expect:, allowEmpty:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| normal | directions | – | pos |
| tol | number (degrees) | 5 | |
| where | predicate (faces) | – | |
| tag | string or list of strings | – | |
| material | string | – | |
| sides | whole number | – | |
| near | points | – | |

Fails with `unknown-tag` if `tag` names a tag that doesn't exist (the first such in a list),
then with `unknown-material` if `material` names a material not in the material table.
Candidates: every face, ascending. Filters: `normal`: `dot(normal(f), d) >= cosd(tol)` with d
the unit direction, for any of a list's; `tag`: the face has the tag, or any of a list's; `material`: the face has
that material; `sides`: the corner count equals sides. Then where, near, and Commit(face).

### select.edges

`select.edges where:, axis:, boundary:, sharp:, angle:, tag:, near:, add:, sub:, and:, expect:, allowEmpty:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| where | predicate (edges) | – | |
| axis | axis | – | |
| boundary | boolean | – | |
| sharp | boolean | – | |
| angle | number (degrees) | – | |
| tag | string or list of strings | – | |
| near | points | – | |

Fails with `unknown-tag` for an unknown tag. Candidates: every edge (a, b) in edge order.
Filters:

- `axis` k: `|norm(P(b) - P(a))[k]| < 0.9998477` excludes the edge (0.9998477 ≈ cos 1°).
- `boundary`: (the edge has exactly one face) equals boundary. Loose edges have no face.
- `sharp`: (the edge's *sharp* attribute is set) equals sharp.
- `angle`: the edge must have exactly two faces f0 < f1, and
  `acosd(clamp(dot(normal(f0), normal(f1))))` must be `> angle` (clamp to [-1, 1]: a value above
  1 becomes 1, below -1 becomes -1).
- `tag`: some face of the edge has the tag, or any of a list's.

Then where, near, and Commit(edge).

### select.verts

`select.verts where:, tag:, near:, add:, sub:, and:, expect:, allowEmpty:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| where | predicate (vertices) | – | |
| tag | string or list of strings | – | |
| near | points | – | |

Fails with `unknown-tag` for an unknown tag. Candidates: every vertex. Filter `tag`: some face
using the vertex has the tag, or any of a list's. Then where, near, and Commit(vert).

### select.tagged

`select.tagged tag, add:, sub:, and:, expect:, allowEmpty:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| tag | string or list of strings | | pos, req |

Fails with `unknown-tag` for an unknown tag. H: the faces with the tag, or with any of a list's
(an empty list has none). Commit(face).

### select.last

`select.last group, add:, sub:, and:, expect:, allowEmpty:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| group | string | | pos, req |

Fails with `unknown-group` if the current groups have none with this name. A face or vertex group
gives H = its elements whose index is below the current face (vertex) count. An edge group gives
H = the current edges equal to one of its vertex pairs; pairs that are no longer edges are
ignored. Commit(the group's kind).

### select.loop, select.ring

`select.loop near, add:, expect:` and `select.ring near, add:, expect:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| near | points | | pos, req |

Fail with `selection` if the mesh has no edges. The picked edges are Nearest(near, all edges)
(2.18, `edgedist2`). H starts empty. For each picked edge in edge order, walk from it, adding
edges to H; a walk stops at an edge already in H (from this or an earlier walk). Commit(edge).

**Loop walk** from e0 = (a, b): add e0; then for each end v = a, then v = b: with e = e0, repeat:
o = Next(v, e); stop if there is none or o is in H; add o; v = the other end of o; e = o.
Next(v, e):

- if e has exactly one face: the edges at v other than e that have exactly one face; if there is
  exactly one, that edge, else none;
- otherwise: none unless v has exactly 4 edges (loose edges count); then the first edge at v (edge
  order) other than e that shares no face with e.

**Ring walk** from e0: add e0; then for d = 0, 1, if e0 has more than d faces: f = face d of e0,
e = e0, and repeat: o = Across(f, e); stop if there is none or o is in H; add o; stop unless o has
exactly two faces; f = the face of o other than f; e = o. Across(f, e): none unless f is a quad;
else the edge from the first corner k (in corner order) such that neither `fv(f, k)` nor
`fv(f, k+1)` is an end of e, to `fv(f, k+1)`.

### select.all

`select.all mode`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| mode | one of `'face' \| 'edge' \| 'vert'` | `'face'` | pos |

Selects every face, every edge or every vertex, with that kind. Never fails, even on an empty
mesh.

### select.none

`select.none` — no parameters. Empties the selection; the kind stays.

### select.invert

`select.invert` — no parameters. In the current kind, the selection becomes the elements not in
the current selection read as that kind (so selected edge pairs that are no longer edges are
dropped).

### select.mode

`select.mode mode`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| mode | one of `'face' \| 'edge' \| 'vert'` | | pos, req |

The selection becomes SelFaces, SelEdges or SelVerts, with that kind.

### select.linked

`select.linked` — no parameters. Fails with `selection` if SelVerts is empty. In the current kind,
the selection becomes: faces whose corner 0 lies in a touched part (2.19); vertices in a touched
part; edges (a, b) with a in a touched part.

### select.grow, select.shrink

`select.grow steps` and `select.shrink steps`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| steps | whole number | 1 | pos |

Fail with `arguments` if steps < 1, then with `selection` if count is 0. Repeat steps times, in
the current kind, with C the current selection read as that kind:

- **faces**: `In` = vertices of faces in C, `Out` = vertices of faces not in C. Grow: a face is
  selected if it is in C or has a corner in `In`. Shrink: if it is in C and has no corner in
  `Out`.
- **vertices**: for each edge (a, b) with exactly one end in C, the end in C goes to `Out` and the
  other to `In`. Grow: C ∪ `In`. Shrink: C \ `Out`.
- **edges**: `In` = ends of edges in C, `Out` = ends of edges not in C. Grow: an edge is selected
  if it is in C or has an end in `In`. Shrink: if it is in C and has no end in `Out`.

### select.boundary

`select.boundary` — no parameters. need faces. The selection becomes the edges with exactly one
face in SelFaces, edge kind. An empty result is not an error.

## 6. Transforms

Transforms move vertices. They leave the selection as it is and expose no groups. Each works on
V = need verts (fails with `selection` when empty). While mirror editing is on, they are
mirrored (6.2).

### 6.1 Falloff

`move`, `align`, `moveTo` and `connect` take `near` (points), and `drag` its first point: they work on the vertices nearest
each point (2.18, NearestAll of one point at a time) instead of the selected ones, of all vertices, or of the selected ones when
the selection kind is *vert* and it isn't empty. V is then those vertices: how one points at a few corners of a shape
without selecting them. Fails with `arguments` if
a vertex is nearest to two of the points. The selection is unchanged.

A point meant for an element that isn't selected takes a selected one far from it. So `near` that chooses
among the selected elements, here and in `paint`, reports the warning `near-unselected` for each point
whose distance (2.18) to some unselected element is at most 1e-6 but to every selected one is more.

`move`, `scale` and `rotate` take:

| parameter | type | default | flags |
| --- | --- | --- | --- |
| falloff | number (radius) | – | |
| curve | one of `'smooth' \| 'linear' \| 'sharp' \| 'root' \| 'sphere' \| 'constant'` | `'smooth'` | |

Without `falloff`, the moved vertices are V and every weight is 1. With it: fails with `arguments`
unless falloff > 0. Every vertex of V has weight 1. For every other vertex u, ascending: `d` is the
smallest `dist(P(u), P(v))` over v in V (in order, replaced only by a strictly smaller value); if
`d >= falloff` the weight is 0, else with `t = 1 - d / falloff` the weight is `t` (linear),
`t * t` (sharp), `sqrt(t)` (root), `sqrt(2 * t - t * t)` (sphere), 1 (constant), or
`t * t * (3 - 2 * t)` (smooth). The moved vertices are all vertices with weight > 0, ascending.

### 6.2 Mirror editing

While mirror editing is on (`symmetry a, at: c`, section 3), an edit of one side of a mesh that
is symmetric across the plane `a = c` is made on both sides, the way a modeler's mirror editing
works. This covers the operations that only move vertices (`move`, `scale`, `rotate`, `align`,
`snap`, `moveTo`, `drag`, `push`, `randomize`, `circularize`, `twist`, `taper`, `bend`):

1. Before the operation, every vertex v gets its **twin**: its mirror twin across `a = c` (2.22),
   or none.
2. The operation runs as usual. A vertex is **moved** when its position differs from before.
3. For each moved vertex v, ascending, with twin t:
   - v on the plane (t is v, or v was within 1e-6 of the plane before the operation): coordinate
     a of `P(v)` is set back to its value before the operation, so v stays on the plane; if t is
     v, nothing more;
   - t is another vertex, not moved, and not set by an earlier v: `P(t)` becomes `P(v)` with
     coordinate a replaced by `c + (c - P(v).a)` (for v on the plane, where v is: two parts
     meeting on the plane move together);
   - otherwise nothing (no twin, or the operation moved both).
4. If moved vertices have no twin, the warning `asymmetric` lists them: they moved alone.

While mirror editing is on, `scale` fails with `arguments` if its factor mirrors (product below 0,
as below).

It also covers the UV operations (section 10) except `uv.mirror`. After one has run on L (the selected
faces, or with `near` those it found):

1. Every vertex gets its mirror twin across `a = c` (2.22).
2. For each face f of L, ascending, that has UVs, with mirror face g (2.23):
   - no mirror face: f is listed in the warning `asymmetric`;
   - g is f (symmetric itself), g is in L, or g was set by an earlier face: nothing;
   - otherwise each corner of g gets the UV of f's corner at its twin, and g gets *has-UV*.

So mapping one side maps the other side's faces with the same texels, mirrored, as `uv.mirror`
would.

It covers the face and edge attributes too: `material`, `paint`, `smooth`, `flat`, `fan`, `markSharp`,
`markSeam` and `crease` change the mirror images of what they change the same way (see each).
Tags don't follow it: a tag names a part (a left wing is not a right wing).

Of the operations that change the mesh's topology it covers `merge`, whose position belongs to one
side (see merge). The others work on what is selected, both sides when both are.

### move

`move offset, x:, y:, z:, near:, falloff:, curve:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| offset | [x, y, z] | – | pos |
| x, y, z | number | 0 | |

The offset is given whole, or by the axes it moves along (Blender's *G Z*): `move z: -1.5` is
`move [0, 0, -1.5]`. Fails with `arguments` with both or neither.

For each moved vertex u in order: `P(u) = P(u) + offset` without falloff, else
`P(u) = P(u) + offset * w(u)`.

### scale, rotate

`scale factor, x:, y:, z:, pivot:, falloff:, curve:` and `rotate axis, degrees, x:, y:, z:, pivot:, falloff:, curve:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| factor (scale) | number or [x, y, z] | – | pos |
| x, y, z (scale) | number | 1 | |
| axis (rotate) | direction | – | pos |
| degrees (rotate) | number | – | pos |
| x, y, z (rotate) | number (degrees) | 0 | |
| pivot | pivot | `'median'` | |

A number factor s means (s, s, s). The factor is given whole or by axis: `scale x: 0.5` is
`scale [0.5, 1, 1]`; `scale` fails with `arguments` with both or neither. The rotation is
`R = rot(k, degrees)` with k the unit axis, or `R = euler([x, y, z])` (1.2), about X first, then Y, then
Z: `rotate z: 90` is `rotate 'z', 90`. `rotate` fails with `arguments` unless either both `axis` and
`degrees` are given and none of x, y, z, or some of x, y, z and neither of them.

**Pivots.** A point argument is the pivot. `'median'`, `'bounds'`, `'origin'`, `'cursor'` give one
pivot (2.15, over V). `'individual'` gives one pivot per **group**: the vertices of V connected
through edges whose both ends are in V. Groups are numbered by their lowest vertex; each pivot is
the median of the group's vertices, ascending. A moved vertex not in V (falloff) uses pivot 0.

For each moved vertex u in order, with pivot c: `r = P(u) - c`; `q = c + r ⊙ factor` (scale) or
`q = c + R r` (rotate); `P(u) = q` without falloff, else `P(u) = lerp(P(u), q, w(u))`.

**Mirroring scale.** For `scale` without falloff, if `factor.x * factor.y * factor.z < 0`
(evaluated left to right), every face all of whose corners are in V is reversed (Reverse, 2.12).

### align

`align x:, y:, z:, near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| x, y, z | number | – | |

Each vertex of V gets the given coordinates. Fails with `arguments` if none is given (after need verts).

### snap

`snap grid, round:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| grid | number | | pos, req |
| round | one of `'nearest' \| 'zero'` | `'nearest'` | |

Snaps the selected vertices to a grid (Blender's *Selection to Grid*): a turned or round shape on the
round numbers a hand-made model has. Fails with `arguments` unless grid > 0. Each coordinate x of each
vertex of V becomes `k * grid` with `k = floor(abs(x / grid) + 0.5 + 1e-9)`, negated when x < 0: half
away from zero, and what is half in decimals counts as half (0.35 on a grid of 0.1 goes to 0.4, though
binary64 has neither exactly). With `round: 'zero'` it is `k = floor(abs(x / grid) + 1e-9)`: towards
zero, as an old tool that kept whole numbers did (a middle at 8.75 at 8.7). When a whole number n of
steps makes a meter, that is, `n = round(1 / grid)` is at least 1 and `|n * grid - 1| <= 1e-12`, it is
`k / n` instead: the number one would write, 0.3 and not 3 * 0.1.

### moveTo

`moveTo target, pivot:, near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| target | point or cursor | – | pos, req |
| pivot | one of `'median' \| 'bounds' \| 'origin'` | `'median'` | |

`t` is the target (the cursor for `'cursor'`), c the pivot point of V (2.15), `d = t - c`. Each vertex of V:
`P(v) = P(v) + d`.

### drag

`drag from, to`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| from | point | – | pos, req |
| to | point | – | pos, req |

Pulls a corner to another place, as with the mouse in an editor: the vertices at `from` (6.1) go to `to`. It takes one
corner, so that each step is one move. Several that go the same way, or to the same height, are a `move` or an
`align` with `near`.

### push

`push distance`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| distance | number | | pos, req |

First the vertex normal n(v) (2.5) of every vertex of V is computed, then each vertex moves:
`P(v) = P(v) + n(v) * distance`. A vertex with no faces doesn't move.

### randomize

`randomize amount, seed:, normal:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| amount | number | | pos, req |
| seed | whole number | 0 | |
| normal | boolean | false | |

The generator is SplitMix64 ([numerics.md](numerics.md) §6) seeded with
`S xor (s * 0x9E3779B97F4A7C15 mod 2^64)`, where S is the file's seed (see `seed`) and s the
`seed` argument as a 64-bit two's-complement integer. Each call starts this stream afresh. For
each vertex v of V, ascending, with `r() = unit() * 2 - 1`:

- normal false: `x = r()`, `y = r()`, `z = r()` in that order;
  `P(v) = P(v) + (x * amount, y * amount, z * amount)`.
- normal true: `t = r()`; `P(v) = P(v) + n(v) * (t * amount)`, where n(v) is the vertex normal
  (2.5). The normals of all vertices of V are computed before any vertex moves.

## 7. Topology

### extrude

`extrude amount, mode:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| amount | number or [x, y, z] | | pos, req |
| mode | one of `'region' \| 'normals' \| 'individual'` | `'region'` | |

**Acts on**: if the selection kind is *edge*, or *vert* with SelFaces empty, the edges: fails with
`selection` if SelEdges is empty, else **edge extrusion**. Otherwise **face extrusion** of
L = need faces.

**Face extrusion.**

1. Regions: with mode `individual` every face of L is a region of its own, in order; otherwise
   the regions of L (2.1).
2. For each region R, in order:
   1. `n` = region normal of R (2.3).
   2. If mode is `normals` and amount is a number: D = even normals of R (2.4).
   3. **Detach** R. B = boundary of R (2.2); if B is empty, fails with `topology` (a closed
      surface). A vertex used by R **needs a copy** if it is an end of an edge of B, an end of any
      loose edge, or is used by a face not in R. For each face of R in order and each corner in
      order, a vertex that needs a copy and has none yet gets one: a new vertex at the same
      position. Each face of R then has its corners replaced by their copies where they exist
      (they keep their UVs, and *has-UV* and *fan*). For each edge `(a, b, f)` of B in order, append the **side face**
      `[a, b, copy(b), copy(a)]` with template f.
   4. **Move**: each vertex used by R's faces (in face order, then corner order, each once):
      `P + amount` for a vector amount; `P + D(s) * amount` when D exists, where s is the vertex
      the copy was made from (or the vertex itself if it isn't a copy); otherwise
      `P + n * amount`.
3. Groups: `sides`, the side faces in creation order; `cap`, the faces of all regions (region by
   region). The selection becomes the cap faces.

**Edge extrusion.** Fails with `arguments` unless amount is a vector o. `Dup(v)` is v's copy,
created on first use as a new vertex at `P(v) + o`.

1. For each edge (a, b) of SelEdges in edge order: with two or more faces, fails with `topology`.
   With one face f: let `p → q` be the edge as f runs it (`p = a` if f has the corner a followed by
   b, else `p = b`). Append `[q, p, Dup(p), Dup(q)]` with template f (`Dup(p)` is created before
   `Dup(q)`) and record the outer pair `(Dup(p), Dup(q))`. With no face (a loose edge): keep the
   pair for step 2.
2. The chains (2.6) of the kept pairs; a branch fails with `topology`.
3. For each chain `c0 … c(m-1)` in order:
   - A closed chain is oriented away from its center: `ctr = mean(P(c0) … P(c(m-1)))`,
     `score = Σ dot(cross(P(c(i+1)) - P(ci), o), mid(P(ci), P(c(i+1))) - ctr)` over i = 0 … m-1
     (indices mod m); `rev = score < 0`. Open chains have `rev = false`.
   - For i = 0 … m-1 (closed) or 0 … m-2 (open): `a = ci`, `b = c(i+1 mod m)`; if rev,
     `a = c((m-i) mod m)`, `b = c((m-i-1) mod m)`. Append `[a, b, Dup(b), Dup(a)]` with no
     template (`Dup(b)` is created before `Dup(a)`) and record `(Dup(a), Dup(b))`.
4. CleanLoose (2.10).
5. Group `sides`: the new faces in creation order. The selection becomes the recorded pairs, edge
   kind.

### inset

`inset thickness, depth:, individual:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| thickness | number | | pos, req |
| depth | number | – | |
| individual | boolean | false | |

L = need faces. Regions as in `extrude` (every face alone when individual). For each region R in
order:

1. `n` = region normal of R.
2. B = boundary of R; empty fails with `topology`. Scanning B in order, if `a` of an entry already
   started an earlier entry, or its `b` already ended one, fails with `topology` (the border
   touches itself; the diagnostic names that entry's `a`).
3. For each entry `i = (v, b_i, f_i)` of B in order: let `j = (a_j, v, f_j)` be the entry ending at
   v; if there is none, fails with `topology`. Then
   ```
   n1 = normal(f_j),  n2 = normal(f_i)
   e1 = norm(P(v) - P(a_j)),  e2 = norm(P(b_i) - P(v))
   d1 = norm(cross(n1, e1)),  d2 = norm(cross(n2, e2))
   dir = d1 + d2;  if len(dir) < 1e-6: dir = d1;  dir = norm(dir)
   cs = dot(dir, d1);  if cs < 0.2: cs = 0.2
   ```
   append the vertex `P(v) + dir * (thickness / cs)` as inner(v).
4. Each face f of R has its corners replaced by inner(v) where defined. If f has UVs or colors it keeps them:
   its picture stays in place, so its layers and its colors at inner(v) are those of f as it was before the
   step at `P(inner(v))` (2.8, with Q that f).
5. For each entry `(a, b, f)` of B in order, append the ring face `[a, b, inner(b), inner(a)]` with
   template f. If f has UVs or colors, so does it, the same way: f's own at a and b, and those of f as it was
   at the inner two.
6. If depth is given: each vertex used by R's faces (face order, corner order, once):
   `P + n * depth`.

Groups: `ring`, all ring faces in creation order; `inner`, the faces of L. The selection becomes L.

### loopCut

`loopCut x:, y:, z:, near:, cuts:, selected:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| x, y, z | numbers (plane positions) | – | |
| near | [x, y, z] | – | |
| cuts | whole number | 1 | |
| selected | boolean | false | |

Fails with `arguments` if more than one of x, y, z is given. With `selected: true`, need verts
(else `selection`), and the **scope** is the vertices of the touched parts (2.19); an edge is in
scope when both ends are. Without it every edge is in scope. Only edges with at least one face
are ever candidates.

**CutRing(r, t, c, snap)**, for a ring r (2.17) with edges `(A_i, B_i)`, i = 0 … ne-1, and
parameters `t[i][j]`, j = 0 … c-1:

1. For i in order, j in order: `p = lerp(P(A_i), P(B_i), t[i][j])`; with snap (axis k, value s),
   `p[k] = s`; append p as `N[i][j]`.
2. For each i in order: InsertVerts(A_i, B_i, N[i][0 … c-1]) (2.7).
3. For i = 0 … (closed ? ne : ne - 1) - 1, while i is below the ring's face count: the family is
   `[face i]`; for j in order: `u = N[i][j]`, `w = N[(i+1) mod ne][j]`; the first face g of the
   family that has corners at both u and w is split, SplitFace(g, corner of u, corner of w), and
   the new face joins the family (none found fails with `topology`); the pair (u, w) is a new
   edge.

**Ring by point** (no x, y, z): fails with `arguments` without near, then unless cuts is in
1..100. The picked edge is the candidate in scope with the smallest `edgedist2(near, e)` (first in
edge order on ties); none fails with `topology`. CutRing(Ring(picked), t, cuts, no snap) with
`t[i][j] = (j + 1) / (cuts + 1)`.

**Planes** (axis k from x, y or z): the values are sorted ascending (stable). For each value s in
order:

1. Candidates: edges (a, b) in scope (recomputed for every value, since earlier cuts add
   vertices) that cross the plane strictly: `P(a)[k] < s < P(b)[k]` or `P(a)[k] > s > P(b)[k]`.
2. If near is given and there are candidates, the candidates become the edges of Ring(e), where e
   is the candidate with the smallest `edgedist2(near, e)`, first on ties.
3. No candidates fails with `topology`.
4. Rings: for each candidate e in edge order not yet visited: r = Ring(e); if any edge of r
   doesn't cross the plane strictly, fails with `topology`; all edges of r are visited.
5. Each ring in order: CutRing(r, t, 1, snap k to s) with
   `t[i][0] = (s - P(A_i)[k]) / (P(B_i)[k] - P(A_i)[k])`, read before cutting that ring.

Group `edges`: the new edges (u, w) in creation order. The selection becomes these edges.

### subdivide

`subdivide cuts`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| cuts | whole number | 1 | pos |

Fails with `arguments` unless cuts is in 1..64. Let `n = cuts + 1`.

**Edges** (selection kind *edge*): cuts the selected edges, as an editor's subdivide of edges, and
leaves the faces around them with the new corners (`connect` splits them where wanted). Fails with
`selection` if SelEdges is empty.

1. For each edge (a, b) of SelEdges in edge order: for k = 1 … cuts append
   `lerp(P(a), P(b), k / n)`.
2. For each of those edges in the same order: InsertVerts(a, b, its points) (2.7).

The selection becomes (vert kind) the new vertices. No groups.

**Faces** (any other selection kind): grid-splits quads, and triangles into triangles like them. L = need
faces. Fails with `topology` if a face of L has more than 4 corners.

1. **Edge points**: for each edge (a, b) of a face of L, in edge order: for k = 1 … cuts append
   `lerp(P(a), P(b), k / n)` as `E(a,b)[k]`.
2. **Grids**, for each face f of L in order, with corners q0 … q3 at positions p0 … p3: a grid
   `G(i, j)`, i, j = 0 … n, has `G(0,0) = q0`, `G(n,0) = q1`, `G(n,n) = q2`, `G(0,n) = q3`. Side s
   (from `q_s` to `q_(s+1) mod 4`) fills, for t = 1 … cuts, the point `E[t]` if `q_s` is the lower
   end of that edge, else `E[cuts + 1 - t]`, at `(t, 0)` for s = 0, `(n, t)` for s = 1,
   `(n - t, n)` for s = 2, `(0, n - t)` for s = 3. Interior points, for j = 1 … n-1 (outer),
   i = 1 … n-1 (inner): `lerp(lerp(p0, p1, i/n), lerp(p3, p2, i/n), j/n)` appended as `G(i, j)`.
   A triangle's grid is the half with i + j ≤ n: `G(0,0) = q0`, `G(n,0) = q1`, `G(0,n) = q2`; its sides
   fill `(t, 0)`, `(n - t, t)` and `(0, n - t)` in the same way; its interior points, for j = 1 … n-1 (outer),
   i = 1 … n-j-1 (inner), are `lerp(lerp(p0, p2, j/n), lerp(p1, p2, j/n), i/(n - j))`.
3. For each edge of step 1 in order: InsertVerts(a, b, E(a,b)[1 … cuts]). This also adds the
   points to unselected faces and loose edges on those edges.
4. For each face f of L in order, for j = 0 … n-1 (outer), i = 0 … n-1 (inner), the quad
   `[G(i,j), G(i+1,j), G(i+1,j+1), G(i,j+1)]`; for a triangle, i = 0 … n-j-1 (inner), the triangle
   `[G(i,j), G(i+1,j), G(i,j+1)]` and, if i < n-j-1, `[G(i+1,j), G(i+1,j+1), G(i,j+1)]`. The first replaces f's
   corners, the others are appended with template f. If f has UVs, the new faces keep its mapping: the corner at `G(i, j)` gets
   what its point is computed from, with f's UVs at q0 … q3 in place of p0 … p3.

The selection becomes the faces of L and all new faces. No groups.

### bevel

`bevel width, segments:, angle:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| width | number | | pos, req |
| segments | whole number | 1 | |
| angle | number (degrees) | – | |

Checks: fails with `arguments` unless width > 0, then unless segments s is in 1..64.

**Beveled edges.** For each edge of SelEdges in edge order: if it doesn't have exactly two faces,
it is skipped when the selection kind is *face*, and otherwise fails with `topology` (the
diagnostic names the edge). With `angle`, an edge whose faces f0 < f1 have
`acosd(clamp(dot(normal(f0), normal(f1)))) > angle` false is skipped. The rest are **beveled**.
None fails with `selection`. V is the vertices of beveled edges, ascending. `bev(a, b)` tells
whether the pair is a beveled edge (as it was at the start; it is never re-derived).

**Fans.** For each v of V, from the faces using v (ascending) `g0 … g(m-1)`: in each face, the
first corner at v gives `prev_i` and `next_i`, its neighbours in the corner list. If two faces
have the same prev, fails with `topology` (non-manifold). The fan starts at the first i (in this
list) such that no face has `next = prev_i`; if there is none the fan is **closed** and starts at
0. From the start, the fan repeatedly goes to the face whose prev equals the current face's next,
until there is none or it comes back. If the fan doesn't reach all m faces, fails with `topology`.
All fans are computed before anything changes. All positions below are the positions at the start
of the step, which bevel never changes.

**Slide and miter points**, for each v of V in order, with the fan faces in fan order (face f,
neighbours p = prev, q = next). Let `u_p = norm(P(p) - P(v))`, `u_q = norm(P(q) - P(v))`,
`sn = len(cross(u_p, u_q))` and `d = width / max'(sn, 0.05)`.

1. For each fan face with exactly one of `bev(v, p)`, `bev(v, q)`: let w be the other neighbour
   (the unbeveled one); add d to w's sum and 1 to its count. Neighbours w are listed in order of
   first occurrence.
2. For each listed w in order: `d = sum / count`, `len = dist(P(v), P(w))`,
   `dir = norm(P(w) - P(v))`. If `d > len * 0.5 + 1e-9`, the edge counts as an overlap. Append
   the **slide point** `S(v, w) = P(v) + dir * (d < len * 0.999 ? d : len * 0.999)`.
3. For each fan face in order, its **corner points** `CP(f, v)` (a list of 1 or 2 vertices):
   both beveled: append the **miter point** `P(v) + (u_p + u_q) * d` and use it; only q beveled:
   `[S(v, p)]`; only p beveled: `[S(v, q)]`; neither: `[S(v, p), S(v, q)]`, or one entry if both
   are the same vertex. A missing `S(v, x)` stands for v itself.

If any edge overlapped, a warning `bevel-overlap` is reported (the step goes on).

**Arcs.** `Arc(v, a, b, e)` gives the s-1 inner points of the round profile from point a to point
b around v, in order from a to b:

- s = 1 or a = b: no points.
- An arc already made for (v, a, b) in this step: its points. One made for (v, b, a): its points
  reversed.
- Otherwise a new arc: `c = P(v)`; if `len2(e) > 0`,
  `c = P(v) + e * ((dot(P(a) - P(v), e) + dot(P(b) - P(v), e)) / 2)`. With `ap = P(a) - c`,
  `bq = P(b) - c`, for i = 1 … s-1: `(sn, cs) = sincosd((90 * i) / s)`, append
  `c + ap * (1 - sn) + bq * (1 - cs)`. These are **arc points**.

**Strips**, for each beveled edge in edge order: f1, f2 its faces (ascending); `v1 → v2` the edge
as f1 runs it. `e1 = CP(f1, v1)` last, `e2 = CP(f2, v1)` first, `h1 = CP(f1, v2)` first,
`h2 = CP(f2, v2)` last; `dir = norm(P(v2) - P(v1))`. End lists:
`End1 = [e1] + Arc(v1, e1, e2, dir) + [e2]` and `End2 = [h1] + Arc(v2, h1, h2, -dir) + [h2]`. An
end whose two points are the same vertex has no arc; it is padded with its last entry to s + 1
entries. The strip is the quads `[End2[k], End1[k], End1[k+1], End2[k+1]]` for k = 0 … s-1, with
template f1. Strips are kept aside (step "Patches" may change them) and added later.

**Faces around beveled vertices.** For each face that is in some fan, ascending: build its new
corner list from its old corners in order: a vertex v without corner points stays; one with
corner points `c0 [, c1]` becomes `c0` (or `c0, Arc(v, c0, c1, 0), c1`). Then every entry equal to
its cyclic successor is dropped, and the list replaces the face's corners (*has-UV* cleared).

**Patches**, for each v of V in order:

1. The ring: for each fan face f (index j) in fan order: the corner points of f with the arc
   between them, as above; then, if the fan is closed or f is not the last fan face, with g the
   next fan face, `a` = last of `CP(f, v)`, `b` = first of `CP(g, v)`: if `bev(v, next_j)` and
   `a ≠ b`, append `Arc(v, a, b, 0)` (these are the strips' end arcs).
2. Remove spurs, repeating until nothing changes (the ring is cyclic): find the first position i
   with `ring[i] = ring[i+1]` and remove entry i; or, if there are at least 3 entries, the first i
   with `ring[i-1] = ring[i+1]`, and remove entries i and i+1. Each removal restarts the scan;
   the two tests are made at each position in that order.
3. Nothing more unless the ring has at least 3 entries and the fan is closed.
4. **Fold**: if the ring has 3 entries and `area < span * span * 1e-4`, where `area` is
   `len(Newell vector of the ring's positions) / 2` and `span` is the largest
   `dist(P(ring[k]), P(ring[0]))` (starting at 0, replaced when larger), and v itself is in the
   ring at index i: with `pa = ring[(i+1) mod 3]`, `pb = ring[(i+2) mod 3]`, the first strip quad
   (strips in order, quads in order) containing both pa and pb at positions ia and ib gets v
   inserted at position ib if `(ia + 1) mod (corner count) = ib`, else at ia. If such a quad
   exists there is no patch for v.
5. **Patch**: R is the ring reversed. If s = 2, R has 6 entries, and arc points and non-arc
   points alternate around R (6 changes going around): `ac` = the sum of R's arc points in order
   times `1.0 / 3`, `mc` = the sum of its other points; append the vertex
   `cp = ac + (ac - mc * (1.0 / 3)) * 0.765`; for each k = 0 … 5 with R[k] not an arc point, a
   quad `[R[k-1], R[k], R[k+1], cp]` (indices mod 6). Otherwise one face R. Patch faces take the
   first face of v's fan as template.

**Assembly.** The strips' faces (strips in edge order, quads in order): from each corner list,
every entry equal to its cyclic successor is dropped; the face is appended only if at least 3
corners remain. Then the patch faces, in order. These new faces are the result.

**Edge attributes.** For each entry (a, b) present before this step, in `(a, b)` order: if
`S(a, b)` or `S(b, a)` exists, OR its flags into `(S(a, b) or a, S(b, a) or b)`. Bevel itself
removes no entry; the end of the step drops those whose pair is no longer an edge.

**End.** The selection becomes the result faces. Then the vertices of V that no face and no
loose edge uses are deleted. Group `bevel`: the result faces.

### bridge

`bridge` — no parameters.

**Orient(loop, closed)**: for the loop's segments `(c_i, c_(i+1))` in order (i = 0 … n-1 when
closed, n-2 when open; indices mod n): if the pair isn't an edge, fails with `topology`; if the
edge has two or more faces, fails with `topology`. At the first segment whose edge has one face
f: if f doesn't run `c_i → c_(i+1)`, the whole loop is reversed (`c_k ↔ c_(n-1-k)`). The loop is
then **anchored**, with face f. If no segment has a face, the loop is **free**.

**Face regions** (selection kind *face*): L = need faces. Fails with `selection` unless L has
exactly two regions (2.1).

1. The pairs: the boundary (2.2) of region 0, then of region 1. The template t is the first face
   of region 0; its material, flags (without *has-UV*) and tags are remembered.
2. Delete the faces of L (vertices stay). C = the vertices those faces used.
3. The chains (2.6) of the pairs. Fails with `topology` unless there are exactly two (a branch
   counts as not two), then unless they have the same length n. A = chain 0, B = chain 1.
4. Each loop is turned to run against its region's boundary, as the faces around it would run
   it: if the pairs hold `(L_0, L_1)` as written (the loop runs as its region's faces do), the
   loop is reversed. This needs no faces around it, so separate plates bridge too. Then B is
   reversed.
5. Rotation: for r = 0 … n-1, `d(r) = Σ_i len2(P(A_i) - P(B_((i+r) mod n)))`; the best r is the
   first, replaced only when `d(r) < best - 1e-12`.
6. For i = 0 … n-1, with `j = (i+1) mod n`, append `[A_j, A_i, B_((i+r) mod n), B_((j+r) mod n)]`
   with the remembered attributes of t.
7. DropUnusedIn(C) (2.11).

The selection becomes the n new faces (the last n faces). Group `bridge`: the same faces.

**Edge loops** (any other selection kind): the pairs of SelEdges.

1. Chains (2.6): fails with `topology` unless there are exactly two (a branch counts as zero),
   then if one is closed and the other open, then unless they have the same length n.
2. A = chain 0, B = chain 1; `ta` = Orient(A), `tb` = Orient(B) (their anchoring faces). If A is
   free and B anchored, A and B swap (the anchored loop leads, the free one is second) and the
   template is tb. Otherwise the template is ta (none for a free A).
3. Candidates for the second loop: first B reversed (`cand_i = B_((n-1-i+r) mod n)`), then, only
   when B is free, B as is (`cand_i = B_((i+r) mod n)`); for each, r = 0 … n-1 for closed loops,
   only r = 0 for open ones. `d = Σ_i len2(P(A_i) - P(cand_i))`; the first candidate wins, replaced
   only when `d < best - 1e-12`.
4. For i = 0 … (closed ? n-1 : n-2), `j = (i+1) mod n`: append `[A_j, A_i, cand_i, cand_j]` with
   the template.
5. CleanLoose.

Group `bridge`: the new faces. The selection becomes the new faces.

### fill

`fill` — no parameters.

Makes a face of what is selected (Blender's F): of the edges round a hole, of a chain of edges and the gap it leaves, or
of vertices, whatever is between them.

**Edges.** An edge of SelEdges with two or more faces is left out when the selection kind is *vert*, whose vertices only
name the edges between them, and fails with `topology` otherwise. Fails with `selection` if SelEdges is empty, and with
`topology` on a branch (2.6). For each chain in order: fails with `topology` unless it has at least 3 vertices. An open chain
is closed by an edge from its last vertex to its first, a new one or the one there is, which has fewer than two
faces (`topology`): the third side of a triangle, or a hole's rim cut short. `rev` = LoopReversed(chain) (2.21). Append the face
`c0 … c(n-1)`, or `c((n-i) mod n)` for i = 0 … n-1 when rev, with template the face of edge
`c0–c1` if it has exactly one, else none. Then CleanLoose.

**Vertices.** With the selection kind *vert* it is one face through all the selected vertices instead if these edges
aren't its border: there are none, a chain has fewer than 3 vertices, there are more chains than one and one of them is
open, or a selected vertex is on none of them and at the place of none of their vertices (`len2 <= 1e-12`).

1. `v0 … v(n-1)`: the selected vertices, ascending, but for those at the place of an earlier one. Fails with
   `selection` if there are fewer than 3.
2. `m` = their median (2.15), `a = P(v0) - m`, and N the first of the vectors `cross(a, P(vi) - m)`, i = 1 … n-1, with
   the greatest len2. Fails with `topology` if that is less than 1e-16: they are in a row. `N = norm(N)`.
3. The angle of v0 is 0, that of vi `atan2d(dot(cross(a, d), N), dot(a, d))` with `d = P(vi) - m`, plus 360 if it is
   negative. The loop `c0 … c(n-1)` is the vertices by their angles (a stable sort): round their middle from v0.
4. Of the edges `ci–c(i+1 mod n)` in order: fails with `topology` if one has two or more faces. The first that has one
   gives the template f, and `rev` is true when f runs `ci → c(i+1)`. If none has, there is no template and `rev` =
   LoopReversed(loop).
5. Append the face, `c0 … c(n-1)` or `c((n-i) mod n)` when rev. Then CleanLoose.

The selection becomes the new faces. No groups.

### gridFill

`gridFill` — no parameters.

1. Fails with `selection` if SelEdges is empty; with `topology` if one of its edges has two or
   more faces; with `topology` unless the chains (2.6) are exactly one closed loop `c0 … c(n-1)`.
2. Orientation: if LoopReversed(c0 … c(n-1)) (2.21), the loop is `lp_i = c((n-i) mod n)`;
   otherwise `lp_i = c_i`.
3. Turn at i: `acosd(clamp(dot(norm(P(lp_i) - P(lp_(i-1))), norm(P(lp_(i+1)) - P(lp_i)))))`.
4. Corners: four times, the index with the largest turn among those not yet chosen (the first on
   ties); then sorted ascending: k0 < k1 < k2 < k3. With `k = k1 - k0`, `l = k2 - k1`: fails with
   `topology` unless `k3 - k2 = k` and `n - k3 + k0 = l`.
5. A k × l Coons grid (2.16) with border `G(i, 0) = lp_((k0 + i) mod n)`,
   `G(i, l) = lp_((k0 + 2k + l - i) mod n)` (i = 0 … k), `G(k, j) = lp_((k0 + k + j) mod n)`,
   `G(0, j) = lp_((k0 + 2k + 2l - j) mod n)` (j = 0 … l); faces with template the face of edge
   `lp_0–lp_1` if it has exactly one face, else none.
6. CleanLoose.

The selection becomes the new faces. No groups.

### delete

`delete only`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| only | one of `'faces' \| 'edges' \| 'verts'` | the selection kind | pos |

Fails with `selection` if count is 0. By kind (`only`, else the selection kind):

- **faces**: need faces; those faces die; candidates are their vertices.
- **edges**: SelEdges (fails with `selection` if empty); every face of those edges dies, every
  loose edge equal to one of them dies; candidates are their ends.
- **verts**: SelVerts die, with every face using one of them and every loose edge touching one;
  candidates are the vertices of the dying faces.

Then every candidate vertex used by no surviving face and no surviving loose edge dies too, and
everything is deleted at once. The selection is emptied (its kind stays).

### dissolve

`dissolve` — no parameters.

**MergeFaces(L, dead)** replaces the faces of list L (L[0] is kept) by one face along their
border: B = boundary of L (2.2); fails with `topology` if B has fewer than 3 edges, or if two
edges of B start at the same vertex. The loop starts at `a` of B's first edge and follows the
edge starting at the current vertex; fails with `topology` unless it uses all of B before
returning. The loop is rotated to start at L[0]'s corner 0 vertex if that vertex is on it, and
becomes L[0]'s corner list. L[1 …] are marked dead.

The merged face keeps the mapping when L was mapped as one: if all faces of L have UVs, in the same
layers, and any two of their corners at one vertex have the same UVs in every layer, each corner gets
its vertex's; otherwise *has-UV* and the layers are cleared. The same for the colors, apart from the
UVs.

**DropCorners(f, D)** removes the corners of face f whose vertex is in the set D; the others keep
their UVs and colors. If fewer than 3 would remain, f is marked dead instead.

By selection kind:

- **face**: L = need faces; C = the vertices of L's faces. For each region (2.1) in order,
  MergeFaces(region). Then the dead faces are deleted, the selection becomes the kept faces, and
  DropUnusedIn(C) (2.11).
- **edge**: fails with `selection` if SelEdges is empty; C = the ends of all edges of SelEdges, D =
  those of the ones with exactly two faces. Union the two faces of every selected edge that has
  exactly two faces (the lower root wins). For each face i that touched such an edge and is its
  group's root (ascending): MergeFaces(touched faces of the group, ascending), when the group has
  more than one face. Then the dead faces are deleted. The vertices of D that are left in the
  middle of a straight side, those with exactly two edges now, (a, v) and (v, b), where with
  `p = P(v) - P(a)` and `q = P(b) - P(v)`: `dot(p, q) > 0` and
  `len(cross(p, q)) <= 0.000001 * len(p) * len(q)`: DropCorners(f, those) for every face f that has
  one, and the dead faces are deleted. Then DropUnusedIn(C), and the selection is emptied (edge kind).
- **vert**: fails with `selection` if SelVerts is empty. For each v of SelVerts in descending
  order (deleting v renumbers only higher vertices, so the lower ones keep their index): skip v
  if no face uses it. If one face uses v, or v has exactly two edges: DropCorners(f, {v}) for each
  face f using v (ascending). Otherwise MergeFaces(faces using v), then, if v is on the border of
  the merged face, DropCorners(it, {v}). The dead faces are deleted, then DropUnusedIn({v}).
  Finally the selection is emptied (vert kind).

So a dissolved vertex is always gone, on an open border too, and a dissolved edge takes the corners
along that it cut into straight sides, but none where the outline bends: the shape stays.

No groups.

### merge

`merge at`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| at | one of `'center' \| 'first' \| 'last' \| 'cursor'` | `'center'` | pos |

V = need verts; fails with `selection` if V has fewer than 2 vertices. The position: `first`, the
lowest vertex's; `last`, the highest's; `cursor`; `center`, the median (2.15). The lowest vertex k
gets that position, Merge (2.9) with every vertex of V targeting k, then CleanLoose. The selection
becomes vertex k (vert kind). No groups.

While mirror editing is on (6.2), the merge of one side is made on the other side too: if every
vertex of V has a mirror twin (2.22) that is another vertex and not in V, the twins W are merged
in the same Merge. The lowest vertex of W gets the position with coordinate a replaced by
`c + (c - position.a)`, and every vertex of W targets it. Otherwise (a vertex without a twin, on
the plane, or with its twin in V) only V is merged. The selection is vertex k alone.

### collapse

`collapse` — no parameters.

V = need verts. Groups of V are its components, found from the vertices of V in order, through the
edges of SelEdges, or when the selection kind is *vert* through edges whose both ends are in V: two
edges selected across a face become two points, though other edges join them. For each group, with its vertices ascending, the lowest gets the
median of the group's positions (2.15) and is the target of all of them. The selection becomes
these lowest vertices (vert kind). Then Merge (2.9), which renumbers them, and CleanLoose. No
groups.

### weld

`weld distance`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| distance | number | 0.0001 | pos |

V = SelVerts, or every vertex when SelVerts is empty. Fails with `arguments` if distance < 0.
`d2 = distance * distance`. Every vertex targets itself. O is V sorted by x coordinate (stable).
For each v of V in ascending order whose target is still itself: scan O forward from v's position
while `x(O_j) - x(v) <= distance`, then backward while `x(v) - x(O_j) <= distance`; each w > v
whose target is still itself and with `len2(P(w) - P(v)) <= d2` targets v. Merged vertices keep
v's position. If any vertex was targeted: Merge (2.9), CleanLoose. No groups.

### bisect

`bisect x:, y:, z:, at:, normal:, clear:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| x, y, z | numbers (plane positions) | – | |
| at | [x, y, z] | (0, 0, 0) | |
| normal | direction | +Z | |
| clear | one of `'none' \| 'outer' \| 'inner'` | `'none'` | |

L = need faces; C = the vertices of L's faces. **Planes**, in order: one per value of x (point
`unit(0, value)`, normal +X), then of y, then of z; then, if at or normal is given, the plane
through at with the unit normal. The x, y, z planes have an **axis** k. No plane fails with
`arguments`.

The **set** starts as L. For each plane (point o, unit normal n) in order:

1. Distances: `d(v) = dot(P(v) - o, n)` for every vertex, with `|d(v)| < 1e-9` set to 0.
2. Cut: for each edge (a, b) in edge order that belongs to a face of the set and has
   `d(a) < 0 < d(b)` or `d(a) > 0 > d(b)`: `t = d(a) / (d(a) - d(b))`,
   `p = lerp(P(a), P(b), t)`, and for an axis plane `p[k] = o[k]`; append p (its d is 0). Then
   for each cut edge in that order, InsertVerts(a, b, [p]) (2.7), which also affects faces outside
   the set.
3. Split: for each face f of the set that existed before this plane, ascending: let the on-plane
   corners be those with d = 0. Skip unless f has corners with d > 0 and with d < 0. Fails with
   `topology` unless there are exactly two on-plane corners k1 < k2. Skip if they are adjacent
   (`k2 - k1 = 1`, or `k1 = 0` and `k2` is the last corner). Otherwise SplitFace(f, k1, k2); the
   new face joins the set. (Faces made by this split are not split again by the same plane.)
4. Clear: with `outer`, every face of the set whose corners have some d > 0 and none d < 0 is
   deleted; with `inner`, those with some d < 0 and none d > 0. The set follows the renumbering.

After all planes, the selection becomes (edge kind) every edge (a, b) of a face of the set, in
edge order, such that for some plane both `|dot(P(a) - o, n)| < 1e-9` and
`|dot(P(b) - o, n)| < 1e-9`. Then DropUnusedIn(C plus every vertex created by this step) (2.11).
No groups.

### duplicate

`duplicate` — no parameters.

L = need faces. For each face of L in order and each corner in order, a vertex without a copy gets
one (a new vertex at the same position). CopyFaces(L, copy, no flip) (2.13), keeping UVs. Edge
attributes: CopyAttrs(copy, vertex count before the step) (2.14). The selection becomes the new
faces. No groups.

### split

`split` — no parameters.

Disconnects faces from the rest of the mesh where they are, as an editor's *split* (Blender's Y)
does, so they can be moved apart from what they touched. L = need faces. A vertex used by a face
of L **needs a copy** if it is used by a face not in L or is an end of a loose edge. For each
face of L in order and each corner in order, a vertex that needs a copy and has none yet gets one,
`copy(v)`: a new vertex at the same position. Each face of L then has its corners replaced by
their copies where they exist, keeping its UVs and colors. Edge attributes: CopyAttrs(M, vertex
count before the step) (2.14) with `M(v) = copy(v)`, or v for a vertex used by L without a copy.
The selection becomes the faces of L (face kind). No groups.

### flip

`flip` — no parameters. L = need faces; Reverse (2.12) each face of L. Selection unchanged. No
groups.

### triangulate

`triangulate` — no parameters.

L = need faces. For each face f of L in order with more than 3 corners: triangulate it
([output.md](output.md)) into triangles T0 … T(m-1) (corner indices of f); append T1 … T(m-1) in
order as faces (their vertices) with template f; then f's corner list becomes T0. When f has
UVs, every triangle takes f's UV pairs of its corners and has *has-UV*. Triangles of L stay as
they are. The selection becomes the faces of L and all new faces.
No groups.

### connect

`connect near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| near | two points | – | |

Splits faces between two of their corners, as an editor's *connect* (Blender's J) does: the way to
choose the diagonal a quad is split along, or to cut a polygon in two. L = need verts, or with `near` the vertices at
its two points (6.1; `arguments` if they aren't two). For each
face f that existed before the step, ascending: let its selected corners be those whose vertex is
in L. With fewer than two, f is skipped; with more than two, the step fails with `topology`. With
two, k1 < k2: skipped if they are neighbours (`k2 - k1 = 1`, or `k1 = 0` and `k2` is the last
corner), or if the line between them doesn't run inside f (`knife`, 6), as across the hollow of an L;
otherwise SplitFace(f, k1, k2) (2.8), both faces keeping f's mapping. Fails with `topology`
if no face was split.

The selection becomes (edge kind) the new edges `(v(k1), v(k2))`. With `near` it is unchanged, and both parts of a
selected face are selected.

### knife

`knife path, selected:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| path | line | | pos, req |
| selected | boolean | false | |

Cuts faces along a line drawn on them from point to point, as an editor's knife does (Blender's K, from the first click
to Enter). A point is a corner of a face, a point on an edge, which gets a corner there, or a point inside a face, where
the line bends. The line starts and ends at a corner or on an edge. A closed one, its last point where its first is, can
start inside a face too, if it comes to an edge somewhere. From one point to the next it runs straight across as many
faces as there are, and every face it lies on is cut, whichever part it is of: a line runs on from a wall to the roof
laid on it, and cuts both sides of a card. It takes one line, so that each step is one cut: the next one can start at
its points and cross it. A straight cut from corner to corner is a `connect`, one through a whole ring of faces a
`loopCut`, one across the selected faces a `bisect`.

The *candidates* are all faces, or with `selected: true` need faces, and the faces cut from them. Point p
is **on** face f at its first corner within 0.001 of p in every coordinate, or else on the edge of f with the
smallest `segdist2(p, edge)` (the first of equals in corner order) if that is within 0.001²; two points are
in the same **place** if `len2(q - p) <= 0.001²`. A point in the same place as the one before it is left
out, unless the line has two points.

1. The line fails with `topology` where it turns straight back: at b, for its points a, b, c in a row with
   `d1 = b - a`, `d2 = c - b`, `dot(d1, d2) < 0` and `len2(cross(d1, d2)) <= 1e-12 * len2(d1) * len2(d2)`.
2. If its first point is on no candidate, it has to be closed: at least 4 points, the last in the place of the first.
   For each point w after the first, in order, with u the one before it: if the line **leaves** (3) from u towards w at
   x, it starts at x instead and goes on with w; otherwise, if w is on a candidate, it starts at w and goes on with the
   point after it. Either way it goes round and ends where it starts. Fails with `topology` if there is no such point.
3. The line leaves from u towards w if no candidate has both (a face **has** a point with `facedist2 <= 0.001²`, 2.18)
   and none of its edges met (5) by the line between them with `(1 - s) * len(d1) > 0.001`:
   of the edges (a, b) that it meets with `(1 - s) * len(d1) > 0.001`, over the candidates that have u,
   ascending, and their edges in corner order, but for those with `segdist2(u, edge) <= 0.001²`, at the one with the
   smallest s, the first of equals. x is where it crosses it (7). It doesn't leave if there is none.
4. It is cut a **stretch** at a time, each from a point p on a candidate to another, q, by way of the points M between
   them, which are on none. At first p is its first point and M is empty. For each further point w: as long as M isn't
   empty or w is on no candidate, and the line leaves from the last point of M, or from p, towards w at x, the stretch
   from p to x is cut, and p is x and M empty. Then, if w is on a candidate, the stretch from p to w is cut, and p is w
   and M empty; if not, w is appended to M. Fails with `topology` if M isn't empty at the end. A stretch fails with
   `topology` if p and q are in the same place, or if a part of it meets (5) another part, not the one before or after it.
5. The line from p towards q **meets** an edge (a, b) with `d1 = q - p`, `d2 = P(b) - P(a)`, `r = P(a) - p`,
   `n = cross(d1, d2)`, `s = dot(cross(r, d2), n) / len2(n)`, `t = dot(cross(r, d1), n) / len2(n)` and
   `e = 0.001 / len(d2)` if `len2(n) > 1e-12 * len2(d1) * len2(d2)`, `s * len(d1) > 0.001`, `s <= 1`,
   `-e <= t <= 1 + e` and `dot(r, n)^2 <= 0.001^2 * len2(n)`: at s, near neither its start nor off the edge. It
   **passes** a point c with `s = dot(c - p, d1) / len2(d1)` if `s * len(d1) > 0.001`, `s <= 1` and
   `len2(c - p - d1 * s) <= 0.001^2`. An edge along it (`len2(n)` not greater than that) it meets where it passes
   the first of its ends: at a's s with t = 0, or at b's with t = 1 if it passes only b, or b sooner.
6. **Cut(p, q, M)**: a candidate f that p and q are on **has** the line in these cases. With points in M, if it
   has all of them (3) and the line from none of p, M, q to the next meets an edge of f with
   `(1 - s) * len(d1) > 0.001`. With none, if p and q are on one edge of f (its two ends, an end
   and a point of it, or two points of it), where the line is already; or if it runs inside f: it passes none of f's
   corners and meets none of its edges, but for those p or q is on, with `(1 - s) * len(d1) > 0.001`, and its middle `m = mid(p, q)` is in
   f. That is so when, with the normal's dominant axis (1.2) left out and the other two called u and v in axis order, an odd
   number of f's edges (a, b) have `(a.v > m.v) != (b.v > m.v)` and
   `m.u < (b.u - a.u) * (m.v - a.v) / (b.v - a.v) + a.u`. Each candidate that has the line and existed before the
   stretch, ascending, is cut, unless the line is on its edge: for p and then q, if it is on an edge of f, with
   ends a < b, a new vertex v at the point is put there by InsertVerts(a, b, [v]) (2.7) with
   `t = dot(p - P(a), P(b) - P(a)) / len2(P(b) - P(a))`, so that every face with that edge gets the corner; then a new
   vertex for each point of M is appended; then SplitFaceBy(f, p's corner, q's, M, Q) (2.8), the lower corner
   first when M is empty. Q is the face f was cut from, as it was before the step.
7. If no candidate has the stretch: with points in M the step fails with `topology`. Without, it **crosses** an
   edge on the way: of the edges (a, b) that it meets, over the candidates f that p is on, ascending, and their
   edges in corner order, but for those that p is on, the one with the smallest s, the first of equals. Fails
   with `topology` if there is none: the line leaves the faces. It crosses at `x = P(a)` if `t <= e`, `P(b)` if
   `t >= 1 - e`, else `lerp(P(a), P(b), t)`: Cut(p, x, []), and the rest from x to q in the same way.

Fails with `topology` if no face was cut. The faces cut keep their attributes and their picture, *fan*
excepted. The selection becomes (edge kind) the edges the cuts made; with `selected: true` (face kind) the candidates,
for the next line.

### rotateEdge

`rotateEdge ccw:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| ccw | boolean | false | |

Turns edges between two faces, as an editor's *rotate edge* does: the way to change the diagonal
two triangles share, or where two polygons meet. The pairs of SelEdges are read first (none fails
with `selection`). For each pair in order, with the faces as they are by then: fails with
`topology` unless it is an edge with exactly two faces, f < g. Its ends are named so that f runs
a → b; fails with `topology` unless g runs b → a. The **loop** around both faces: a, then g's
corners after a up to b, then b, then f's corners after b up to a; n corners, a at 0 and b at
m - 1, where m is g's corner count. The new edge joins loop corners p = m - 2 and q = n - 1, each
end a corner back along the loop (clockwise, seen from the faces' front), or with ccw p = 1 and
q = m, a corner on; fails with `topology` if they are joined by an edge already. f's corners
become the loop's p … q and g's q … n - 1, 0 … p; both keep their index, material, flags and
tags. Each corner keeps the UVs (every layer) and color it had, a's and b's from f. If f and g
differ in *has-UV*, in their colors' presence or UV layers, or in a's or b's UVs or colors, both
lose their UVs, colors and layers. The edge attributes of (a, b) are removed.

The selection becomes (edge kind) the new edges.

### poke

`poke offset`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| offset | number | 0 | pos |

L = need faces. For each face f of L in order (n corners `c0 … c(n-1)`): append the vertex
`center(f) + normal(f) * offset` (c); append the triangles `[c, c_k, c_(k+1 mod n)]` for
k = 1 … n-1 with template f; f's corner list becomes `[c, c0, c1]`. If f has UVs (and in every layer it
has), the triangles keep them: a corner its own, the center the mean of f's corners' (their sum in
corner order, per coordinate, divided by n), so the picture stays where it was as long as it is laid
on f evenly. The same for f's colors. The selection becomes the faces of L and all new faces. No
groups.

### circularize

`circularize radius:` (mirrored while mirror editing is on, 6.2)

| parameter | type | default | flags |
| --- | --- | --- | --- |
| radius | number | – | |

The pairs: with selection kind *face*, the boundary (2.2) of L = need faces; otherwise SelEdges.
Fails with `selection` if there are none, with `topology` on a branch (2.6). For each chain
`c0 … c(n-1)` in order: fails with `topology` unless it is closed. With `p_i = P(c_i)`:

```
ctr = mean(p0 … p(n-1))
nrm = norm(Newell vector of p0 … p(n-1))
r   = radius if given, else (Σ dist(p_i, ctr)) / n
u   = p0 - ctr;  u = norm(u - nrm * dot(u, nrm))
w   = cross(nrm, u)
```

then for i in order, `(s, c) = sincosd((360 * i) / n)` and
`P(c_i) = ctr + (u * (r * c) + w * (r * s))`. Only positions change. Selection unchanged. No
groups.

### spin

`spin axis, degrees, steps:, center:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | direction | | pos, req |
| degrees | number | | pos, req |
| steps | whole number | | req |
| center | point or cursor | the cursor | |

k is the unit axis, C the center. Fails with `selection` if SelEdges is empty, then with
`arguments` unless steps is in 1..1024, then with `topology` on a branch (2.6). `full` is
`|degrees| >= 360`; `rings` is steps when full, else steps + 1.

For each chain `c0 … c(n-1)` in order:

1. Vertices, for each i in order (outer) and s = 1 … rings-1 (inner): `rel = P(c_i) - C`; if
   `len2(rel - k * dot(rel, k)) < 1e-18` the vertex is on the axis and `id(s, i) = c_i`; else
   append `C + rot(k, (degrees * s) / steps) rel` as `id(s, i)`. `id(0, i) = c_i`.
2. Orientation: `a = id(0, 0)`, `b = id(0, 1 mod n)`, `c = id(1 mod rings, 1 mod n)`;
   `nv = cross(P(b) - P(a), P(c) - P(b))`; `m = mid(P(a), P(c)) - C`;
   `radial = m - k * dot(m, k)`; flip = `dot(nv, radial) < 0`.
3. Faces, for s = 0 … steps-1 (outer) and i over the segments (0 … n-1 closed, 0 … n-2 open;
   inner), with `r0 = s`, `r1 = (s+1) mod rings`, `i1 = (i+1) mod n`: the candidates
   `[id(r0,i), id(r0,i1), id(r1,i1), id(r1,i)]`, with the 2nd and 4th swapped when flip. Keep a
   candidate unless it equals the previous kept one, or it is the 4th and equals the first kept.
   With 3 or more kept, append that face with no template.

Then CleanLoose. The selection becomes the new faces. No groups.

## 8. Modifiers

### mirror

`mirror axis, at:, merge:, selected:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | axis | `'x'` | pos |
| at | number | the plane's (below) | |
| merge | number | 0.001 | |
| selected | boolean | false | |

Without `at`, the plane is mirror editing's (`symmetry`) when it is on across the same axis, else
`axis = 0`.

L: with selected, the faces of the touched parts (2.19; every face when count is 0); otherwise
every face. Fails with `arguments` if merge < 0. The **used** vertices are those of L's faces,
plus, when not selected, the ends of every loose edge. When not selected, fails with `topology`
if there are no faces and no loose edges.

1. For each used vertex v, ascending, with `x = P(v)[axis]`: if `|x - at| <= merge`, v is on the
   plane: `P(v)[axis] = at` and `M(v) = v`. Otherwise append a copy of P(v) with
   `[axis] = at + (at - x)` as `M(v)`.
2. CopyFaces(L, M, flip) (2.13).
3. When not selected: for each loose edge (a, b) that existed before, in order, unless both ends
   map to themselves, append the loose edge `M(a) – M(b)` (skipped if equal to an existing one).
4. CopyAttrs(M, vertex count before the step) (2.14), then CleanLoose.

The selection becomes the faces of L and all new faces. No groups.

### symmetrize

`symmetrize side, at:, merge:, selected:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| side | one of `'-x' \| '+x' \| '-y' \| '+y' \| '-z' \| '+z'` | `'-x'` | pos |
| at | number | the plane's (as `mirror`) | |
| merge | number | 0.001 | |
| selected | boolean | false | |

One half of the model becomes the mirror image of the other (Blender's Symmetrize), whatever it was:
its shape, UVs, colors, materials, tags and edge marks. `side` is the half that stays, an axis and the
direction from the plane `axis = at`. A face across the plane that is its own mirror image stays in one
piece, with its picture; any other is cut there.

The plane and L are `mirror`'s, but without `selected` L is only the faces: loose edges stay as they
are. Fails with `arguments` if merge < 0. `s(v)` is `P(v)[axis] - at`, negated for a `-` side: positive
on the side that stays.

1. For each vertex v used by L, ascending: if `|P(v)[axis] - at| <= max'(merge, 1e-9)`, `P(v)[axis] = at`.
2. With the mirror twins across the plane (2.22): a face of L with some `s(v) > 0` and some `s(v) < 0`
   whose mirror face (2.23) is itself **stays whole**. For each of these, ascending, and each of its
   corners v with `s(v) > 0`: M(v) is v's twin, and moves to P(v) with
   `[axis] = at + (at - P(v)[axis])`.
3. The other faces of L are cut as by steps 1 to 3 of `bisect`, by the plane through `unit(axis, at)`
   with the normal +axis. The faces this makes join L.
4. Every face of L that doesn't stay whole and has some `s(v) < 0` is deleted. Fails with `topology`
   if L is then empty.
5. K = the faces of L that don't stay whole and have some `s(v) > 0`. For each vertex v used by K,
   ascending, that has no M(v): with `s(v) = 0`, `M(v) = v`; otherwise append a copy of P(v) with
   `[axis] = at + (at - P(v)[axis])` as M(v).
6. The flags of each edge attribute entry (a, b) are removed when both vertices were used by L before
   the step, neither has `s > 0` and at least one has `s < 0`. Then CopyFaces(K, M, flip) (2.13) and
   CopyAttrs(M, vertex count before step 5) (2.14).
7. DropUnusedIn(the vertices used by L before the step, and those made by it) (2.11).

The selection becomes the faces of L and the new faces. No groups.

### array

`array count:, offset:, rotate:, scale:, merge:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| count | whole number | | req |
| offset | [x, y, z] | (0, 0, 0) | |
| rotate | record `{axis, degrees, pivot}` | – | |
| scale | number or [x, y, z] | (1, 1, 1) | |
| merge | number | – | |

L = need faces. Fails with `arguments` unless count is in 1..1000, then if merge is given and
negative. The `rotate` record is checked when the step runs, failing with `arguments` if: it has
a field other than axis, degrees, pivot; degrees is missing or not a number; axis is a string
that isn't a direction, a list of 3 numbers whose `norm` is zero, or anything else; pivot is not
a list of 3 numbers. axis defaults to +Z (a direction string gives its unit vector, a list its
`norm`), pivot to (0, 0, 0). `R = rot(axis, degrees)`, or the identity without `rotate`. A number
scale s means (s, s, s).

U = the vertices of L's faces, ascending; `prev(v) = v`. For copy number 1 … count-1:

1. For each v of U in order: `p = P(prev(v)) - pivot`; append `(R (p ⊙ scale) + pivot) + offset`
   as `M(v)`; `prev(v) = M(v)`.
2. CopyFaces(L, M, flip) with flip true when `scale.x * scale.y * scale.z < 0` and the copy
   number is odd (an even copy is mirrored an even number of times).
3. CopyAttrs(M, vertex count before the step).

The selection becomes the faces of L and the `(count - 1) · |L|` last faces. If merge is given:
W = U and all copies, ascending; every vertex targets itself; for each w of W in order whose
target is itself, each later w' of W whose target is itself and with
`len2(P(w') - P(w)) <= merge * merge` targets w; if any did, Merge (2.9). No CleanLoose. No groups.

### solidify

`solidify thickness, offset:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| thickness | number | | pos, req |
| offset | number | -1 | |

L: every face when count is 0, else need faces. Fails with `arguments` unless offset is in -1..1.
`t` = thickness, `o` = offset.

1. D = even normals of L (2.4). B = boundary of L (2.2), taken now.
2. For each vertex v used by L, ascending: append `P(v) - D(v) * (t * (1 - o) / 2)` as `I(v)`.
3. For each such v, ascending: `P(v) = P(v) + D(v) * (t * (1 + o) / 2)`.
4. CopyFaces(L, I, flip) (2.13): the inner faces.
5. For each edge `(a, b, f)` of B in order: append the rim face `[b, a, I(a), I(b)]` with
   template f.
6. CopyAttrs(I, vertex count before the step) (2.14).

Groups: `outer` (L), `inner` (the inner faces), `rim` (the rim faces). The selection becomes L and
all new faces.

### subsurf

`subsurf levels`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| levels | whole number | 1 | pos |

Fails with `arguments` unless levels is in 1..4. Each level: the **affected** faces are every face
when count is 0, else the faces of the touched parts (2.19). Then one Catmull-Clark step on them,
and the selection becomes the affected faces and all new faces (face kind). No groups.

**One step** (the mesh as it is at the start of the step; edges, faces of edges and so on in their
model order; F an affected face, E an edge of an affected face, v a vertex of an affected face):

1. Face points: `FP(F) = center(F)`.
2. An edge E = (a, b) is **hard** if it doesn't have exactly two faces or has the *crease*
   attribute. Edge point: `EP(E) = mid(P(a), P(b))` if hard, else
   `(P(a) + P(b) + (FP(f0) + FP(f1))) * 0.25` with f0 < f1 its faces (`(P(a) + P(b))` is summed
   first).
3. Vertex v, with P = P(v), n = the number of edges at v (loose edges included), and the hard
   edges among them (loose edges are never hard) h0, h1, … in edge order:
   - no hard edge: `Q = (Σ FP(f) over faces using v) * (1.0 / nf)` with nf their count;
     `R = (Σ mid(P(a), P(b)) over edges at v) * (1.0 / n)`;
     `P' = (Q + R * 2 + P * (n - 3)) * (1.0 / n)`;
   - exactly two: `P' = (P * 6 + (P(o0) + P(o1))) * 0.125`, o0, o1 the other ends of h0, h1;
   - otherwise `P' = P`.
4. Append the edge points (edge order), then the face points (face order). Then every v moves to
   P'.
5. Edge attributes: for each entry (a, b) present now, in `(a, b)` order, whose pair is an edge of
   an affected face: remove its flags from (a, b) and OR them into (a, EP) and (EP, b).
6. For each affected face F ascending, with corners `c0 … c(n-1)` and `E_k` the edge from `c_k` to
   `c_(k+1)`: the quads `[c_k, EP(E_k), FP(F), EP(E_(k-1))]` for k = 0 … n-1 (indices mod n);
   k = 0 replaces F's corners, the others are appended with template F. If F has UVs, the quads keep
   its mapping, laid evenly: `c_k` has F's UVs there, `EP(E_k)` the `lerp` at 0.5 of those at `c_k` and
   `c_(k+1)`, `FP(F)` the mean of all F's (their sum in corner order, divided by n).
7. CleanLoose.

### twist, taper, bend

`twist degrees, axis:, from:, to:, pivot:`, `taper factor, axis:, from:, to:, pivot:`,
`bend degrees, toward:, axis:, from:, to:, pivot:` (mirrored while mirror editing is on, 6.2)

| parameter | type | default | flags |
| --- | --- | --- | --- |
| degrees (twist, bend) | number | | pos, req |
| factor (taper) | number | | pos, req |
| toward (bend) | direction | | req |
| axis | axis | `'z'` | |
| from | number | lowest coordinate | |
| to | number | highest coordinate | |
| pivot | [x, y, z] | bounds center | |

**Setup.** V = SelVerts, or every vertex when SelVerts is empty; fails with `topology` if V is
empty. k is the axis, `h(p) = p[k]`. from and to default to the smallest and largest `h` over V;
fails with `arguments` unless `to > from`. The pivot defaults to the bounds pivot of V (2.15).
`t(p) = clamp((h(p) - from) / (to - from))` with clamp to [0, 1] (`< 0` → 0, `> 1` → 1). Each
vertex of V, ascending:

- **twist**: `P = pivot + rot(unit(k, 1), degrees * t(P)) (P - pivot)`.
- **taper**: `s = 1 + (factor - 1) * t(P)`; for each component j ≠ k in order:
  `P[j] = pivot[j] + (P[j] - pivot[j]) * s`.
- **bend**: before the loop, `u = unit(k, 1)`, `w = norm(toward - u * dot(toward, u))`; fails with
  `arguments` if `len2(w) = 0`; if degrees is 0 nothing changes; `L = to - from`,
  `R = L / (degrees * (3.141592653589793 / 180))`. Per vertex: `rel = P - pivot`, `h = P[k]`,
  `dd = dot(rel, w)`, `hc` = h clamped to [from, to]; skip the vertex if `h < from`;
  `phi = degrees * (hc - from) / L`; `(s, c) = sincosd(phi)`;
  ```
  nu = from + (R - dd) * s + (h - hc) * c
  nw = R - (R - dd) * c + (h - hc) * s
  base = rel - (u * dot(rel, u) + w * dd)
  P = pivot + (base + (u * (nu - pivot[k]) + w * nw))
  ```

Selection unchanged. No groups.

## 9. Attributes and shading

`material`, `tag`, `untag`, `smooth` and `flat` don't clear the groups ([model.md](model.md)).
None of these operations changes the selection or exposes groups.

### material

`material name`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |

L = need faces. The material is looked up by name and appended to the material table if new; the
faces of L get it. While mirror editing is on (6.2), the mirror face (2.23) of each face of L, if
it has one, gets it too.

### material.define

`material.define name, color:, metallic:, roughness:, emit:, texture:, alpha:, from:, params:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |
| color | [r, g, b] | (0.8, 0.8, 0.8); (1, 1, 1) with a texture | |
| metallic | number | 0 | |
| roughness | number | 0.8 | |
| emit | [r, g, b] | (0, 0, 0) | |
| texture | string (texture name) | none | |
| alpha | one of `'opaque' \| 'cutout' \| 'blend' \| 'add'` | `'opaque'` | |
| from | path (a material file) | none | |
| params | record | none | |

`color` and `emit` are linear RGB (as glTF's `baseColorFactor`): a color seen as `s` on screen
is `s^2.2`, roughly (the sRGB curve). With a texture, the color multiplies the texture's texels
(after they are decoded to linear); white leaves them as they are.

`alpha` tells consumers how to draw the material: opaque (the texture's alpha ignored),
alpha-tested (`'cutout'`: sprite cards, fences), blended by the texture's alpha (`'blend'`), or
**additive** (`'add'`: glows, lights, exhaust, effects): its color (the texture's times `color`) is
added to what is behind it, unlit, so black adds nothing; it hides nothing and isn't hidden by
itself (no depth writes). The material is looked up by name and appended if new (it may be defined before or after faces
use it). Fails with `redefined` if it is already defined; with `arguments` if a color component
is below 0 or above 1; with `arguments` if metallic or roughness is outside 0..1; with
`unknown-texture` if texture names no texture declared by an earlier step. Otherwise its
definition is set to these values.

**Material files.** With `from:`, the material is a material file ([materials.md](materials.md)):
its channels are the material. The step resolves the path ([files.md](files.md)) and loads the
file, then sets each field of `params` as that `param` of the file, in the order written, each
time evaluating the file again ([materials.md](materials.md) §6). Color, metallic, roughness, emit
and texture keep their defaults (for consumers that don't evaluate material files). The
material's tile ([materials.md](materials.md) §3) is its repeat for world-space UV projections,
in place of a texture's `tile:`. The step fails with:

- `arguments` when `color`, `metallic`, `roughness`, `emit` or `texture` is given with `from`,
  when `params` is given without it, for a field that names no `param` of the file, and for a
  value of the wrong kind (a number for a number param, `true`/`false` for a switch, `[r, g, b]`
  for a color);
- `unresolved` when the file can't be resolved or read (or no host was given);
- `version` when the file declares a material version the engine doesn't implement, or another
  version than a material file loaded earlier in the run (one material version per run);
- `material` when the file has errors, or gets one with a parameter set; the message gives the
  first, with its line in the material file.

### material.import

`material.import file, names:, prefix:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| file | path (a model) | | pos, req |
| names | string or list of strings | – (all) | |
| prefix | string | `''` | |

Brings another model's materials here, without its geometry, like Blender's *Append* of materials: a
file of materials (texture pages, glows, their animations) that several models use is written once.
The model is run (`object`, **Referenced models**; it may have no geometry). Its defined materials, in
the order of its material table, or those named, in the order given, come along as an import's do
(`object`, Import, step 3): by name, with `prefix` put in front, with their textures and the UV
layers their frames name; a material or texture already here under that name must have the same
definition (`redefined`). Fails with `arguments` if the model defines no materials, and
with `unknown-material` for a name it defines no material by.

### material.animate

`material.animate name, scroll:, frames:, pixels:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string (material name) | | pos, req |
| scroll | [u, v] per second | – | |
| frames | list of records | – | |
| pixels | boolean | false | |

Animates a material's UVs, as a renderer applies it over time (like an animated texture
transform in Blender's Mapping node, glTF's `KHR_texture_transform`, or a game's flipbook): at
time t in seconds, every face with the material samples its textures at its UVs under a
**transform**, and from a frame's **texture** where it gives one. The material must be defined
by an earlier `material.define` (`arguments`) and not animated already (`redefined`); exactly
one of `scroll` and `frames` is given (`arguments`).

- **scroll** `[a, b]`: `u' = u + a·t`, `v' = v + b·t`. A texture that repeats scrolls without end.
- **frames**: a looping flipbook. Each record has `duration` (seconds, above 0; `arguments`
  otherwise) and either `matrix: [[a, b, c], [d, e, f]]` (`u' = a·u + b·v + c`,
  `v' = d·u + e·v + f`) or any of `offset: [x, y]` (default (0, 0)), `scale` (a number or
  [sx, sy], default 1) and `rotate` (degrees, default 0), which make the matrix
  `a = cosd(r)·sx`, `b = sind(r)·sy`, `d = −sind(r)·sx`, `e = cosd(r)·sy`, `c = x`, `f = y`:
  scale, then rotate the UVs counter-clockwise as the image is seen (v down), then offset
  (`KHR_texture_transform`'s order and direction; the texture appears turned clockwise). Optionally `texture`, a declared texture (`unknown-texture`) shown during that
  frame instead of the material's (not for a material made from a material file, which has no
texture to replace: `arguments`). Optionally `uv`, a UV layer's name (made if new, see
  `uv.layer`; not a name: `arguments`): during that frame each face shows its UVs in that layer
  (its default UVs where it has none there), under the frame's transform. A game's flipbook that
  gives every frame the polygon's corners on the page is one layer per frame, each mapped with
  `uv.set`. Other keys, or more than one of `matrix`, `outline` and offset/scale/rotate, are
  `arguments`; 1 to 4096 frames.
- **outline** `[[x, y], ...]`, instead of a frame's matrix: the frame's polygon on the texture, as
  a game's flipbook gives it, for outlines that are affine images of each other (a quad moved,
  turned or scaled on the page: one transform per frame, where `uv.flipbook` makes a layer per
  frame). Then every frame has an outline (`arguments` otherwise), of 3 or more points [x, y] and
  as many as frame 0's (`arguments`), and the faces are mapped as frame 0's outline o shows them.
  Of o's points 0, i and j (i < j), the pair i, j whose triangle has the largest area
  `|e1x·e2y − e2x·e1y|` (e1 = o_i − o_0, e2 = o_j − o_0; the first such pair, i then j ascending)
  is used; with no area above 0, `arguments`. A frame's matrix carries o onto its outline q: with
  `det = e1x·e2y − e2x·e1y`, f1 = q_i − q_0 and f2 = q_j − q_0, `a = (f1x·e2y − f2x·e1y) / det`,
  `b = (f2x·e1x − f1x·e2x) / det`, `d = (f1y·e2y − f2y·e1y) / det`,
  `e = (f2y·e1x − f1y·e2x) / det`, `c = q0x − (a·o0x + b·o0y)`, `f = q0y − (d·o0x + e·o0y)`
  (frame 0's is the identity). Every point of o must land within 1e-6 of q's (each coordinate,
  `a·x + b·y + c` and `d·x + e·y + f`, in the outline's units); else `arguments`: such frames need
  a layer each. At time t the frame whose span holds `t mod (Σ durations)`
  applies (frames in order, each span from the sum of the durations before it).
- **pixels**: `scroll`, `offset`, `c`, `f` and outlines are in pixels of the material's texture (which
  needs a declared size W × H: `arguments`), and the matrix maps pixel coordinates
  (`x = u·W`, `y = v·H`) to pixel coordinates. The material keeps the transform in UV units:
  `a' = a`, `b' = b·H / W`, `c' = c / W`, `d' = d·W / H`, `e' = e`, `f' = f / H`, scroll
  `(a / W, b / H)`.

Faces are usually UV-mapped as frame 0 shows them, with frame 0 the identity. Renders and bakes
show **time 0**: frame 0's transform and texture (a scroll is the identity at 0). Time is the
consumer's clock: an engine may run a material faster or slower (a tank's treads by its speed).

### tag, untag

`tag name` and `untag name`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |

L = need faces. `tag` appends the tag to the tag table if new and gives it to the faces of L.
`untag` fails with `unknown-tag` if the tag doesn't exist, else removes it from the faces of L.

### paint

`paint color, alpha:, each:, near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| color | number or [r, g, b] (linear, 0..1) | – | pos |
| alpha | number (0..1) | 1 | |
| each | list of colors, each a number or [r, g, b] | – | |
| near | points | – | |

Colors corners (model.md, corner attributes) with `(r, g, b, alpha)`; a number g is the gray
`(g, g, g)`. Exactly one of color and each is given (`arguments`). With `each`, every painted face (or
vertex of V) has a color of its own, in ascending order: as many as there are of them (`arguments`),
and a mirror image takes the color of what it mirrors. With `near`, faces are painted, whatever kind is
selected: those nearest each point (2.18, NearestAll of one point at a time) of the selected faces, or of
all when no faces are selected, and `each` has a color for each point, in the points' order: how one points
at a few faces and names their colors. Fails with `arguments` on another number of colors than points, or if
a face is nearest to two of the points. Fails with `arguments` if a component is
outside 0..1. **Faces**: when the selection kind is *face*, or nothing is selected
(then every face), every corner of those faces. **Vertices**: when the selection kind is *vert* or
*edge*, SelVerts (V): every corner, of any face, whose vertex is in V. With mirror editing on
(`symmetry`), the mirror images are painted too: the mirror face (2.23) of each painted face, or
the mirror twin (2.22) of each vertex of V. Faces are taken in ascending order; a face without
*has-color* first gets white (1, 1, 1, 1) at all its corners, then *has-color*. The selection is
unchanged.

Painting faces gives each face one flat color (a face's tint, or its lighting baked in);
painting vertices colors them on every face around them, blending across the faces.

### smooth, flat

`smooth angle:, weighted:` and `flat`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| angle (smooth) | number (degrees) | – | |
| weighted (smooth) | boolean | false | |

The **shaded faces**: every face when count is 0, else need faces (so a selection that covers
no whole face fails with `selection`). While mirror editing is on (6.2), the mirror faces (2.23)
of those faces are shaded faces too.

- `flat` clears *smooth* and *weighted* on the shaded faces.
- `smooth` sets *smooth* on the shaded faces, and sets *weighted* if weighted is true, else clears
  it. With angle, for each edge in edge order that has exactly two faces f0 < f1, both shaded:
  if `acosd(clamp(dot(normal(f0), normal(f1)))) > angle` the edge gets *sharp*, else *sharp* is
  removed from it.

### fan

`fan on, from:, corner:, along:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| on | boolean | true | pos |
| from | [x, y, z] or list of points | – | |
| corner | whole number or list of them | – | |
| along | line or lines | – | |

How the selected faces are triangulated, without cutting them: the hidden diagonal of a quad, as
3ds Max's Edit Triangulation and Maya's Flip Triangle Edge turn it. L = need faces.

- `fan` gives every face of L the flag *fan* (model.md): it is triangulated as the fan from its
  first corner ([output.md](output.md)). With `from`, each face of L first starts at the first of its
  corners, in order, that is within 0.001 (each coordinate) of one of the points: StartAt (2.12).
  Fails with `arguments` if a face has no such corner. With `corner`, each face of L first starts at
  its corner number `corner`, counted from its first (0) and round (−1 is the last, and a quad's 5
  its 1): for faces an operation made alike, such as an extrusion's sides, or turned over (`flip`
  keeps the first corner, so the back of a card starts at its other end with `corner: 1`). A list of more than
  one has a number for each face of L, in ascending order (`arguments` on a count mismatch), as when a picture
  every face shows (`uv.reset`) is turned on some of them. Fails with
  `arguments` if more than one of from, corner and along are given.
- `along` gives the diagonals themselves, as lines: for each line in order and each point p of it and
  the next, q, the faces of L with a corner within 0.001 (each coordinate) of p and one of q (the first
  such corner of each) that aren't the same or neighbours get *fan* and StartAt that of p. A face that
  already got it from an earlier pair of the step starts where both pairs have an end, so that its fan has
  both diagonals, however they are written: it stays where it starts if this pair has an end there, else it
  goes to the first pair's other end if this pair has one there (and it has had no other pair since), else
  to p. The other faces of L stay as they are. Fails with `arguments` if a pair p, q is in no
  face of L.
- `fan false` clears *fan* on the faces of L: they are triangulated by their shape again. It takes none
  of the others (`arguments`).

While mirror editing is on (6.2), the mirror face (2.23) g of each face f of L, ascending, does as f
does, unless g is in L or was set by an earlier face: it starts at the mirror twin of f's first
corner and gets *fan* (or loses it).

### markSharp, markSeam, crease

`markSharp on`, `markSeam on`, `crease on`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| on | boolean | true | pos |

Fail with `selection` if SelEdges is empty. Each edge of SelEdges gets (on true) or loses (on
false) the *sharp*, *seam* or *crease* attribute respectively. While mirror editing is on (6.2),
so does its mirror edge: the edge between the mirror twins (2.22) of its two vertices, when both
have one and that edge exists.

## 10. UVs

UV coordinates are **normalized texture coordinates**: u to the right, v **down**, (0, 0) at the
image's top-left corner, so pixel x = u · width and y = v · height. Outside 0..1 the texture
repeats. L = need faces in all of these operations. Projections set every corner's UV of the
faces of L and set *has-UV*. The others require UVs: they fail with `uv-missing` if a face of L
lacks *has-UV*. These operations don't change the selection. While mirror editing is on, the
mirror faces of L get mirrored UVs too (6.2).

**Tile.** World-space projections measure the surface in meters and divide by the tile of the
face's texture: `(tu, tv)` is the `tile` of the texture of the face's material (when its
material has one), else (1, 1).

**Projection with axes s, t** (unit vectors in the plane: s to the right, t up, as seen from
outside) of face f: each corner with position p gets
`u = dot(p, s) / tu * scale + ou` and `v = -dot(p, t) / tv * scale + ov`, where (ou, ov) is
`offset` (0, 0 when not given) and scale is 1 when not given. The minus makes the image's top
row appear at the top of the surface.

**Planar axes** for a unit normal n: `up = (0, σ(n.z), 0)` if `|n.z| > 0.999`, else (0, 0, 1);
`t = norm(up - n * dot(up, n))`, `s = cross(t, n)`, where `σ(x) = 1` if `x >= 0`, else -1.

**UV bounds** of a face list: over all corners in face and corner order, `lo` and `hi` per
component (the first corner sets both; later ones replace them when `<` resp. `>`).

**Centering** (`center: [cu, cv]`, after all faces are projected): with the UV bounds of L,
`du = cu - (lo_u + hi_u) / 2`, `dv = cv - (lo_v + hi_v) / 2`; every corner of L: `u + du`,
`v + dv`.

### uv.box

`uv.box along:, scale:, offset:, center:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| along | one of `'x' \| 'y' \| 'z' \| 'long'` | – | |
| scale | number | 1 | |
| offset | [u, v] | (0, 0) | |
| center | [u, v] | – | |

For each face f of L in order, with `n = normal(f)`:

1. Axes by the dominant axis `dom` of n (z, then y, then x on ties; output.md, Projection):
   z: `s = (σ(n.z), 0, 0)`, `t = (0, 1, 0)`; y: `s = (-σ(n.y), 0, 0)`, `t = (0, 0, 1)`;
   x: `s = (0, σ(n.x), 0)`, `t = (0, 0, 1)`.
2. With along: the wanted axis is 0, 1, 2 for `'x'`, `'y'`, `'z'`. For `'long'`, with
   `a0 = (dom + 1) mod 3`, `a1 = (dom + 2) mod 3` and the ranges `r0`, `r1` of the face's corner
   coordinates on a0 and a1 (max − min): a1 if `r1 > r0`, a0 if `r1 < r0`, none if equal. If
   there is a wanted axis and it isn't dom: `s = unit(want)`, `t = cross(unit(dom, σ(n[dom])), s)`.
3. Project f with (s, t).

Then Centering if center is given.

### uv.planar

`uv.planar normal:, along:, scale:, offset:, center:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| normal | direction | from the faces | |
| along | direction | – | |
| scale | number | 1 | |
| offset | [u, v] | (0, 0) | |
| center | [u, v] | – | |

`n` is the unit normal argument, or `norm(Σ Newell vectors of L)` (faces in order), or (0, 0, 1)
when that is zero. With along (unit a): `s = norm(a - n * dot(a, n))` (fails with `arguments`
if zero) and `t = cross(n, s)`; otherwise the planar axes of n. Every face of L is projected
with (s, t), then Centering if center is given.

### uv.cylinder

`uv.cylinder axis:, center:, radius:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | axis | `'z'` | |
| center | [x, y, z] | median of SelVerts | |
| radius | number | 0 | |

The center C defaults to the median pivot (2.15) of SelVerts. For a point q relative to C, with
axis z: `ang(q) = atan2d(q.y, q.x)`, `h = q.z`, `r = hypot(q.x, q.y)`; axis x:
`atan2d(q.z, q.y)`, `q.x`, `hypot(q.y, q.z)`; axis y: `atan2d(q.x, q.z)`, `q.y`,
`hypot(q.z, q.x)`. For each face f of L, with its tile (tu, tv): `ref = ang(center(f) - C)`; for
each corner (position p, `q = p - C`): `a = ang(q)`; if `a - ref > 180`, `a = a - 360`; then if
`a - ref < -180`, `a = a + 360`; if radius > 0, `r = radius`; the UV is
`u = a / 360 * (2 * 3.141592653589793 * r) / tu`, `v = -h / tv`.

### uv.fit

`uv.fit pixels:, rect:, project:, rotate:, flip:, individual:, near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| pixels | [x0, y0, x1, y1] or a list of them | – | |
| rect | [x0, y0, x1, y1] or a list of them | – | |
| project | one of `'planar' \| 'none'` | `'planar'` | |
| rotate | whole number | 0 | |
| flip | one of `'none' \| 'u' \| 'v'` | `'none'` | |
| individual | boolean | false | |
| near | points | – | |

Maps the faces onto a rectangle of the texture, the way atlas-textured models place each
polygon group on a region of a texture page. A list of more than one has a rectangle for each face of
L, in ascending order (`arguments` on a count mismatch): each face is then mapped by itself, as below
with L that face alone, such as the walls of a house, each upright on its own part of the page. With
`individual: true` one rectangle is every face's: each is mapped onto it by itself, the four walls all in
the same picture. (With a list it changes nothing.)

With `near`, here and in `uv.reset`, L is the faces nearest each point (2.18, NearestAll of one point at
a time) of the selected faces, or of all when no faces are selected, as `paint` takes them, and a list has a
rectangle (an outline) for each point, in the points' order: how one names walls by where they stand. Fails
with `arguments` on another number of them than points, or if a face is nearest to two of the points. The
selection is unchanged.

1. **Target.** Exactly one of pixels or rect (`arguments` otherwise). `pixels` are pixel-edge
   coordinates of the texture of the material of L's first face, which must have a declared
   size (w, h) (`arguments` otherwise): the target is `[x0/w, y0/h, x1/w, y1/h]`. `rect` is the
   target in normalized UV. `x1 < x0` mirrors the faces along u and `y1 < y0` along v; equal, they
   fail (`arguments`).
2. **Projection.** With `'planar'`: n = `norm(Σ Newell vectors of L)` (or (0, 0, 1) if zero), and
   every face of L is projected with the planar axes of n (with each face's tile, scale 1, no
   offset). With `'none'`, the faces' current UVs are used (`uv-missing` if any lacks them).
3. **Orient.** For each corner in face and corner order: flip `'u'` negates u, `'v'` negates v;
   then `rotate / 90` quarter turns (rotate must be a multiple of 90, `arguments` otherwise),
   each `(u, v) → (-v, u)`: a quarter turn clockwise as seen in the image. Negative or large
   values reduce modulo 4.
4. **Fit.** With the UV bounds (lo, hi) of L (fails with `topology` unless `hi > lo` in both
   components), every corner becomes `u = x0 + (u - lo_u) / (hi_u - lo_u) * (x1 - x0)` and
   `v = y0 + (v - lo_v) / (hi_v - lo_v) * (y1 - y0)` (target in normalized UV).

### uv.set

`uv.set at:, pixels:, uv:, tol:, fan:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| at | list of 3 to 16 points | | req |
| pixels | [x, y] or list of them | – | |
| uv | [u, v] or list of them | – | |
| tol | number (m) | 0.001 | |
| fan | boolean | false | |

Maps the faces of L the way a **reference polygon** is mapped: `at` lists its corners in order
around it, and exactly one of `pixels` (pixel-edge coordinates in the texture of each face's
material, which must have a declared size: `arguments`) or `uv` (normalized) gives their UVs,
one per corner (`arguments` on a count mismatch or when neither or both are given). This
reproduces hand-made mappings (such as a polygon of an existing texture page) whatever the
new topology: faces split differently than the reference still match it.

1. The reference plane: `n = norm(Newell vector of the at points)` (`arguments` if zero), with
   its planar axes (s, t). Reference corner j has 2D coordinates
   `q_j = (dot(P_j - P_0, s), dot(P_j - P_0, t))`.
2. For each face of L in order and each corner (position p) in order:
   - If p is within tol of a reference corner in every coordinate (the first such corner), the
     corner gets that corner's UV.
   - Otherwise `h = (dot(p - P_0, s), dot(p - P_0, t))` and:
     - **3 corners (barycentric)**: `det = cross(q_1, q_2)`, `b1 = cross(h, q_2) / det`,
       `b2 = cross(q_1, h) / det`; `uv = uv_0 + (uv_1 - uv_0) * b1 + (uv_2 - uv_0) * b2`.
     - **4 corners (inverse bilinear)**: `e = q_1`, `f = q_3`, `g = q_2 - q_1 - q_3`;
       `k2 = cross(g, f)`, `k1 = cross(e, f) + cross(h, g)`, `k0 = cross(h, e)`. If
       `|k2| < 1e-12 * (|k1| + 1e-300)`, `t = -k0 / k1` (0 if k1 = 0). Otherwise
       `w = sqrt(max(k1^2 - 4·k0·k2, 0))`, roots `t1 = (-k1 - w) / (2·k2)`,
       `t2 = (-k1 + w) / (2·k2)`; t is the root closer to the interval 0..1 (its distance
       outside it), t1 on ties. Then with `d = e + g * t`: `s = (h.x - f.x * t) / d.x` if
       `|d.x| >= |d.y|` (0 if d.x = 0), else `(h.y - f.y * t) / d.y`. The UV is
       `uv_0 + (uv_1 - uv_0) * s + (uv_3 - uv_0) * t + (uv_0 - uv_1 + uv_2 - uv_3) * (s * t)`.
     - **5 or more corners (fan)**: the polygon is the fan of triangles (0, j, j + 1),
       j = 1 .. n − 2, each mapped as a 3-corner reference (`det = cross(q_j, q_{j+1})`,
       `b1 = cross(h, q_{j+1}) / det`, `b2 = cross(q_j, h) / det`; a triangle with det 0 is
       skipped). In j order, a triangle's *inside* is `min(b1, b2, 1 − b1 − b2)`; the first
       triangle whose inside is at least −1e−9 is used, else the one with the largest inside (the
       first of equals). `uv = uv_0 + (uv_j − uv_0) * b1 + (uv_{j+1} − uv_0) * b2`. (This is how
       a renderer that draws polygons as fans maps them, as older games' formats do.)
   - (`cross(a, b) = a.x * b.y - a.y * b.x`.) The face gets *has-UV*.
3. With `fan: true` the faces are the reference polygon itself, drawn as the fan from its first
   corner: each face of L must have as many corners as `at`, each within tol of another reference
   corner (`arguments` otherwise). Before step 2 maps it, the face starts at the corner that is at
   P_0 (StartAt, 2.12) and gets *fan*. Where a quad isn't flat, or its UVs aren't an affine image of
   it (a rectangle of the page on a trapezoid), the diagonal shows: this is how to give it the one
   the polygon had where it comes from. With mirror editing on, the mirror faces do the same (see
   `fan`).

### uv.corners

`uv.corners at:, pixels:, uv:, tol:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| at | points | | req |
| pixels | [x, y] or list of them | – | |
| uv | [u, v] or list of them | – | |
| tol | number (m) | 0.001 | |

UVs for places on the surface, as when its points are moved one by one over the image in a UV editor: a
roof of many slopes, or a heap of rubble, in one picture. Exactly one of `pixels` (pixel-edge coordinates
in the texture of each face's material, which must have a declared size: `arguments`) and `uv` (normalized)
has one for each point of `at` (`arguments` otherwise). For each face of L in order and each of its corners in
order: the first point within tol of it in every coordinate gives the corner its UV. A corner at none keeps the
one it has; the step fails with `uv-missing` if the face had none before it. The face gets *has-UV*. Fails with
`arguments` if no corner was at a point.

### uv.reset

`uv.reset pixels:, uv:, fan:, near:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| pixels | outline of 3 to 16 [x, y], or [x0, y0, x1, y1], or a list of them | – | |
| uv | outline of 3 to 16 [u, v], or [u0, v0, u1, v1], or a list of them | – | |
| fan | boolean | false | |
| near | points | – | |

Every face of L shows the same picture, laid on it corner by corner (as Blender's *Reset UVs* gives
every face the whole image): corner k of each face gets point k of the outline. A rectangle
`[x0, y0, x1, y1]` is the outline of its corners from (x0, y0) on, along x first: for an upright wall
whose first corner is at its bottom left, `[left, bottom, right, top]`. A list of more than one
outline has one for each face of L, in ascending order (`arguments` on a count mismatch): each face
shows a picture of its own; with `near` it has one for each point instead (see uv.fit). Exactly one of
`pixels` (pixel-edge coordinates in the texture of each face's material, which must have a declared
size: `arguments`) and `uv` (normalized) gives the outline (`arguments` otherwise, and for fewer than
3 or more than 16 points). Fails with `arguments` if a face of L has another number of corners than
its outline: map the triangles and the quads each with their own. The first corner is the one a face
starts at (`fan from:` and `uv.set fan: true` choose it; else as the operation that made the face left
it). With `fan: true` the faces of L get *fan* too, and with mirror editing on their mirror faces (see
`fan`). UVs of other layers stay.

### uv.move, uv.scale, uv.rotate

`uv.move offset, pixels:, where:`, `uv.scale factor, pivot:, individual:`, `uv.rotate degrees, pivot:, individual:`

| op | parameter | type | flags |
| --- | --- | --- | --- |
| uv.move | offset | [u, v] | pos |
| uv.move | pixels | [x, y] | |
| uv.move | where | predicate (texels) | |
| uv.scale | factor | number or [su, sv] | pos, req |
| uv.rotate | degrees | number | pos, req |
| uv.scale, uv.rotate | pivot | one of `'origin' \| 'bounds'` (default `'origin'`) | |
| uv.scale, uv.rotate | individual | boolean (default false) | |

Every corner (u, v) of the faces of L, which must have UVs, becomes:

- **uv.move**: `(u + du, v + dv)`, with the offset or with `pixels` divided by the size W x H of the face's
  texture, which it must then have (`arguments`, as with both or neither of the two). With `where`, only
  the corners its predicate picks move: it is called for every corner, face by face, with its UV as a list
  of two numbers, `p.x` and `p.y`, in the unit of the move. In pixels they are `u * W` and `v * H`, or the
  nearest whole number when that is within 1e-9. It is called for all of them before any moves;
- **uv.scale**: `(u * su, v * sv)`, about the origin, the image's top-left corner (a number is both);
- **uv.rotate**: with `(s, c) = sincosd(degrees)`, `(u * c - v * s, u * s + v * c)`: about the origin
  too, clockwise as the image is seen.

With pivot `'bounds'` these two are about the middle of the UV bounds of the faces of L, `((lo_u + hi_u) * 0.5,
(lo_v + hi_v) * 0.5)`: it is subtracted from (u, v) before and added after. With individual true (an
`arguments` error with an explicit pivot `'origin'`) each face is about the middle of its own bounds: a box's
faces that all show one picture each turn it in place, `uv.rotate 90, individual: true`. The turn is in UV
units, so a quarter turn on a texture that isn't square also stretches the picture.

### uv.snap

`uv.snap pixels:, round:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| pixels | number | 1 | |
| round | one of `'nearest' \| 'down'` | `'nearest'` | |

Snaps the UVs of the faces of L, which must have them, to the pixels of their texture (Blender's *Snap
UVs to Pixels*): a small texture's texels then end at the faces' edges. `pixels` is the grid's step in
pixels, above 0 (`arguments`). Each face's material needs a texture with a declared size W x H
(`arguments`). Each coordinate u becomes `k * pixels / W`, v with H, where for `x = u * W / pixels`:

- `'nearest'`: `k = floor(abs(x) + 0.5 + 1e-9)`, negated when x < 0, as `snap` rounds;
- `'down'`: `k = floor(x + 1e-9)`: towards the image's top left, as an old tool that kept whole pixels
  did.

### uv.unwrap

`uv.unwrap angle:, margin:, pixels:, rect:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| angle | number (degrees) | 45 | |
| margin | number (pixels) | 2 | |
| pixels, rect | [x0, y0, x1, y1] | the whole texture | |

Cuts L into **charts** and lays them out without overlap at one texel density, ready to bake.

1. **Charts.** `lim = cosd(angle)`. For the faces of L in ascending order, a face not yet in a
   chart starts a new chart (charts are numbered in this order). The chart grows breadth first:
   a queue starts with the seed; each face taken from the queue looks at its edges in corner
   order, and, for an edge not marked *seam*, at the edge's faces in ascending order; a face of
   L not yet in a chart joins the chart (and the queue) when `dot(normal(face), normal(seed)) >= lim`.
2. **Projection.** Each chart is projected with the planar axes of `norm(Σ Newell vectors of
   its faces)` (or (0, 0, 1) if zero), with each face's tile, scale 1, no offset.
3. **Packing** of the charts as islands, as in uv.pack with `turn: true` but without instances
   (charts that happen to project alike are still separate), into the target region (as in
   uv.fit, step 1, but optional: the whole texture (0, 0, 1, 1) by default).

Exposes the group `charts` (the faces of L).

### uv.pack

`uv.pack margin:, pixels:, rect:, turn:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| margin | number (pixels) | 2 | |
| pixels, rect | [x0, y0, x1, y1] | the whole texture | |
| turn | boolean | true | |

Packs the **islands** of L into the region at one texel density.

- **Islands.** Two faces of L are in the same island when they share an edge that has exactly
  those two faces, isn't marked *seam*, and whose two vertices have the same UVs in both faces
  (exact comparison). Islands are numbered in order of their lowest face (union-find with the
  lower root kept).
- **Instances.** An island's *signature* is the list of its corner UVs (faces in ascending order,
  corners in order) sorted by u, then v. An island whose signature equals an earlier island's
  (that isn't itself an instance) is an **instance** of it: it is placed exactly where its
  original is, sharing the same texels. This keeps mirrored or copied geometry sharing texture
  space through a repack.
- **Pixel space.** `(tw, th)` is the declared size of the texture of the first face's material,
  or (1024, 1024) when unknown. The region is `W = (x1 - x0) * tw` by `H = (y1 - y0) * th`
  pixels; margin is in pixels.
- **Turning.** With turn, each island whose UV bounds are taller than wide is turned a quarter
  (`(u, v) → (-v, u)` for all its corners).
- **Order.** Non-instance islands sorted by bounds height (hi_v − lo_v) descending, ties keeping
  island order.
- **Shelves at scale k** (pixels per UV unit): `x = y = margin`, `rowh = 0`; for each island in
  order with `w = (hi_u - lo_u) * k`, `h = (hi_v - lo_v) * k`: if `x + w + margin > W` and
  `x > margin`, start a new row (`y = y + rowh + margin`, `x = margin`, `rowh = 0`); if still
  `x + w + margin > W` it doesn't fit; place the island at (x, y); `x = x + w + margin`;
  `rowh = max(rowh, h)`. Everything fits when `y + rowh + margin <= H` at the end.
- **Scale.** `hi_k = (W - 2·margin) / maxw`, lowered to `(H - 2·margin) / maxh` if smaller (maxw,
  maxh: the largest island width and height in UV units; a zero extent is skipped);
  `lo_k = 0`; 64 bisections: `mid = (lo_k + hi_k) / 2`, `lo_k = mid` if everything fits at mid,
  else `hi_k = mid`. Fails with `topology` if lo_k stays 0 or nothing has extent.
- **Placement** at `k = lo_k`: every corner of an island at (x, y) (an instance uses its
  original's x, y and its own bounds) becomes
  `u = x0 + (x + (u - lo_u) * k) / tw`, `v = y0 + (y + (v - lo_v) * k) / th`.

### uv.layer

`uv.layer name`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | | pos, req |

Makes the UV layer `name` the one the UV operations (`uv.*`, all but `uv.layer`) write from now
on, appending it to the file's layer table if new (model.md); `'default'` is the first layer,
the one written until a `uv.layer` step. Fails with `arguments` for an empty name or a 33rd
layer. A UV step with layer k active runs on layer k as if it were the default layer: k's UVs
and *has-UV* bits take the default layer's place for the step (mirror editing included), then
go back. Other operations carry every layer, as they carry the UVs (model.md, corner attributes).

### uv.flipbook

`uv.flipbook name, layers:, pixels:, uv:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| name | string | – | pos |
| layers | string or list of strings | – | |
| pixels | list of outlines (lists of [x, y]) | – | |
| uv | list of outlines (lists of [u, v]) | – | |

Maps a flipbook given as **outlines**, each frame's polygon corners on the texture (as an old
game's animation lists them), into UV layers: the faces show frame 0 as they are mapped, and each
later frame's layer moves every corner on its own. Exactly one of `pixels` (pixel-edge coordinates
in the texture of each face's material, which must have a declared size) or `uv` (normalized)
gives the outlines o_0 … o_N (`arguments` if neither or both). Fails with `arguments` for N < 1, or
when an outline has another number of points than o_0. Exactly one of `name` and `layers` names
the layers (`arguments` if neither or both): layer k, for k = 1 … N, is `name` followed by k, or
the k-th of `layers` (which must have N names, none empty: `arguments`). Naming the layers lets
flipbooks share them: faces whose first frames differ write the same outline into the same layer,
each from its own first outline. Each layer is made if new (as `uv.layer` does); fails with
`arguments` for an empty name or if one of them is the current layer.

L = need faces. For each face of L, ascending: it must have UVs in the current layer (else
`arguments`). For each of its corners in order, i is the first point of o_0 within 1e-6 (each UV
coordinate) of the corner's UV in the current layer (none fails with `arguments`); for each k,
the corner's UV in layer k becomes o_k's point i, and the face gets UVs in layer k. The order of
an outline's points doesn't have to follow the faces' corners, only match point for point from
frame to frame. The current layer and the selection stay. Mirror editing doesn't apply: it reads
each face's own UVs, so select both sides.

### uv.mirror

`uv.mirror axis, at:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| axis | axis | `'x'` | pos |
| at | number | the plane's (as `mirror`) | |

Each face of L takes the UVs of its **mirror image**, so both halves of a symmetric model use
the same region of the texture (and a bake only needs to render one half).

1. Each vertex's twin is its mirror twin across `axis = at` (2.22).
2. For each face f of L in order: if some corner's vertex has no twin, f is *missing*. If every
   corner's twin is the vertex itself, f lies in the plane and keeps its UVs. Otherwise its
   mirror image is its mirror face (2.23); if there is none or it is f, f is missing. The mirror
   image must have UVs (`uv-missing`, naming that face). Each corner of f gets the UV of the
   mirror image's corner at its twin, and f gets *has-UV*.
3. If any face is missing, the step fails with `topology`, listing them.

## 11. Baking

### bake

`bake texture, from:, map:, sun:, sunColor:, sky:, ground:, sunAngle:, aoDistance:, samples:, supersample:, cage:, reach:, padding:, seed:, floor:, range:`

| parameter | type | default | flags |
| --- | --- | --- | --- |
| texture | string | | pos, req |
| from | string (object name) | | req |
| map | one of `'lit' \| 'albedo' \| 'ao' \| 'normal' \| 'roughness' \| 'metallic' \| 'emission' \| 'opacity' \| 'height'` | `'lit'` | |
| sun | direction toward the sun | (−0.4, −0.5, 0.77) normalized | |
| sunColor | [r, g, b] | (1, 0.96, 0.9) | |
| sky | [r, g, b] | (0.55, 0.62, 0.72) | |
| ground | [r, g, b] | (0.35, 0.33, 0.3) | |
| sunAngle | number (degrees) | 2 | |
| aoDistance | number (m) | 0.5 | |
| samples | whole number 1..4096 | 64 | |
| supersample | whole number 1..8 | 2 | |
| cage | number (m) | 0.1 | |
| reach | number (m) | 0.1 | |
| padding | whole number 0..64 | 4 | |
| seed | whole number | 0 | |
| floor | boolean | true | |
| range | [lo, hi] (m) | [−reach, cage] | |

Records a **bake**: the object `from` (the source, e.g. a high-poly detail model) is rendered
onto the UV layout of the selected faces of the current object (the **owners**) into the
texture. The pixels are computed separately (spec/bake.md; plob_bake in the library). The step
itself:

1. L = need faces, all with UVs (`uv-missing` otherwise).
2. The texture must be declared (`unknown-texture`), without `file` (`arguments`: a bake writes a
   texture, it doesn't overwrite an image file), with a size (`arguments`), and not baked by an
   earlier step (`redefined`).
3. `from` must name an existing object (`unknown-object`) that has faces (`topology`); it may be
   the current object itself.
4. The bake keeps copies of the current object's mesh and of the source's mesh as they are at
   this step, the owner list L, and the parameters. `sun` is normalized (`arguments` if zero). The
   bake's seed is the operation's seed XOR the file's seed (`seed` step). `cage`, `reach` and
   `sunAngle` can't be negative, `sunAngle` must be below 180 and `aoDistance` must be positive
   (`arguments`). `range` (the heights map `'height'` writes from black to white) needs hi > lo
   (`arguments`).
5. The texture is marked *baked*.
6. With map `'lit'` or `'albedo'`: if faces of the source are in a material that has a texture
   (as defined at this step) the bake won't apply, because the face has no UVs or the texture
   has no `file` (bakes read only file textures, spec/bake.md), the step reports the warning
   `bake-untextured` with their count, at the center of the first of them (ascending). Such faces
   bake in their material's plain color.

Faces outside L that map onto the same texels (a mirrored half, repeated tiles) show the baked
pixels too; only the owners decide what the texels show.
