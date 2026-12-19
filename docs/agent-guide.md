# Writing PLOB3D models: a guide for agents

A PLOB3D file is the list of steps a person would take to box-model something in Blender. You
write steps, run `plob render`, look at the picture, and write the next steps. This guide is
everything you need for that loop. The full reference is [spec/operations.md](../spec/operations.md),
and `plob ops NAME` prints any operation's options.

## The loop

1. Write steps up to a **selection**, then `plob render model.plob`. In `out/model.png` the
   selected faces are red. Selected faces hidden behind others show as red hatching, so you can
   see a face on the far side. Selected edges are orange.
2. Check the selection before you act on it. Then write the operation (extrude, inset, ...)
   and render again.
3. Read positions off the grids. The front, right and top views are orthographic with labelled
   grids in meters. Use them to write `where:` predicates and `at:` points.
4. On an error, `plob render` shows the state before the failing step (or the found elements for
   a failed `expect:`) with the error underneath. `plob render model.plob --at 12 --focus`
   shows the state after step 12, zoomed onto its selection.
5. `plob check model.plob` lists diagnostics with line numbers. It exits non-zero on errors.

## Conventions

- Meters. **Z is up.** The model's **front faces −Y**: the front view looks along +Y, with x to
  the right. The right view looks along −X, the top view down −Z.
- Angles are degrees everywhere: `rotate 'z', 90`, `sind(30)`. There are no radian functions.
- The first line is `plob3d 0.1`.

## The language in one screen

```
plob3d 0.1
# comment
let W = 0.44, D = 0.42                 # constants, evaluated once; can't be redefined
let lx = W / 2 - 0.04                  # arithmetic: + - * / %, comparisons, and/or/not
let P = [0, 0, 1] + [W, 0, 0] / 2      # vectors are lists; + - * / work element-wise
let front = f => f.normal.y < -0.99    # one-expression helper (here a face predicate)

add.cube size: [W, D, 0.04], at: P, tag: 'seat'     # operation, then named options
select.faces where: f => front(f) and f.z > 0.4, expect: 1
extrude 0.1                                          # positional argument
```

- An operation line is the name, then its positional arguments, then `name: value` options. A
  long statement continues onto the next line after a comma, an operator, or inside brackets.
- There are no loops, conditionals or procedures. For repeated parts, model one and copy it with
  `duplicate` + `move`, `mirror` or `array`.
- Built-ins: `abs sqrt hypot min max floor ceil round trunc sign pow exp log sind cosd tand
  asind acosd atand atan2d clamp lerp len length dot cross normalize dist PI`.
- Predicates (`where:`) get an element:
  - face: `f.x f.y f.z` (center), `f.normal`, `f.area`, `f.sides`, `f.material`,
    `f.has('tag')`, `f.facing('-z')`, `f.facing([0, 1, 0], 10)`
  - edge: `e.x e.y e.z` (midpoint), `e.a`, `e.b`, `e.length`, `e.dir`, `e.axis`, `e.boundary`,
    `e.faces`, `e.angle` (dihedral), `e.sharp`, `e.has('tag')`
  - vertex: `v.x v.y v.z`, `v.co`, `v.valence`, `v.boundary`, `v.has('tag')`

## Selection is the craft

Almost every operation acts on the current selection. New geometry from `add.*` becomes the
selection.

| want | write |
| --- | --- |
| faces facing a direction | `select.faces '+z'` (within 5°; `tol:` changes it) |
| by position or shape | `select.faces where: f => abs(f.x) > 0.18 and f.z < 0.1` |
| a part you named earlier | `select.tagged 'turret'`, or `tag: 'turret'` inside a query |
| what the last operation made | `select.last 'sides'` (extrude), `'ring'`/`'inner'` (inset), `'edges'` (loopCut), `'bevel'`, `'inner'`/`'rim'` (solidify) |
| edges | `select.edges axis: 'z', where: e => e.z > 0.4`, `select.loop near: [x, y, z]`, `select.ring near: ...` |
| vertices | `select.verts where: v => v.has('hull') and v.y < -1.5` |
| combine | `add: true`, `sub: true`, `and: true` on any query |
| whole parts | `select.linked` grows the selection to whole connected parts |

**Always put `expect: N` on selections you're about to act on.** When an earlier change alters
the topology, the file then fails at the selection with "expected 4 faces and found 6", and the
render shows the six, instead of silently extruding the wrong faces later.

## Operations you'll use most

| operation | |
| --- | --- |
| `add.cube size:, at:, divisions:, tag:` | also `add.plane`, `add.grid`, `add.cylinder` (segments, radius, depth, cap, axis), `add.cone`, `add.uvSphere`, `add.quadSphere`, `add.torus`, `add.circle` (a loose ring to extrude or fill) |
| `loopCut x: [..]` / `y:` / `z:` | cut every quad ring crossing those planes, exactly on them. `near:` picks one ring, `selected: true` cuts only the selected parts. `loopCut near: p, cuts: 3` spaces cuts evenly. |
| `extrude d` | selected faces along their region normal. `mode: 'individual'` per face, `mode: 'normals'` keeps an even thickness. `extrude [x, y, z]` extrudes by a vector (also border or loose edges). |
| `inset t, depth:` | inner faces stay selected. `individual: true` insets each face separately. |
| `bevel w, segments:, angle:` | selected edges (a face selection uses all its edges). `angle: 30` bevels only edges sharper than 30°, the usual chamfer for a whole part. |
| `move [x,y,z]`, `scale s \| [sx,sy,sz]`, `rotate axis, deg` | `pivot: 'median' \| 'bounds' \| 'origin' \| 'individual' \| 'cursor' \| [x,y,z]`. `falloff: r` gives proportional editing. |
| `align z: 0` | snap coordinates, e.g. flatten feet onto the floor |
| `mirror 'x'` | everything, or `selected: true` for the selected parts. Vertices on the plane are shared. |
| `array count:, offset:, rotate: { axis:, degrees:, pivot: }` | copies of the selected faces |
| `bridge` | two selected face regions (removed and tunnelled) or two edge loops |
| `delete`, `dissolve`, `merge`, `weld`, `fill`, `gridFill`, `duplicate`, `flip` | |
| `subdivide cuts:`, `subsurf levels`, `solidify t`, `bisect z: 0, clear: 'inner'`, `spin`, `circularize` | |
| `twist`, `taper`, `bend` | deform the selection along an axis |
| `material 'name'`, `material.define 'name', color: [r, g, b]` | |
| `tag 'name'`, `smooth angle: 35`, `flat`, `markSharp` | |
| `marker 'name', at: [x, y, z], dir: '-y'` | attachment points for the game: turret pivots, muzzles, exhausts |
| `expect closed: true, maxTris: 2000` | checks on the finished model |

## Habits that work

- **Block out with loop cuts.** Put an edge wherever a later part needs one, then select by
  position. `loopCut x: [-lx, lx]` on a slab gives you corner squares to extrude legs from.
- **Tag every part when you add it** (`tag: 'leg'`), and use `v.has('leg')` / `f.has('leg')`
  in predicates. Tags survive extrudes, bevels, mirrors and arrays.
- **Model one, then copy.** Build one wheel, then `array` it. Build the left half, then
  `mirror 'x'`.
- **Bevel last**, with `angle: 30` on a whole tagged part. Bevels multiply the face count and
  make later selections harder.
- **Name the intent in comments** above each block. People read the file as a recipe.

## Diagnostics you'll meet

| code | meaning, and what to do |
| --- | --- |
| `expect` | your selection count changed: look at the render, fix the predicate |
| `empty-selection` | nothing matched: check positions against the grids |
| `unknown-option` | misspelled option. The message suggests the right one. |
| `topology` | the operation can't work on this selection (e.g. a loop cut whose ring leaves the plane: use `near:` or `selected: true`) |
| `non-manifold-edge`, `flipped`, `zero-area` | the step broke the mesh. Undo the idea or change the selection. |
| `non-planar`, `coincident`, `bowtie`, `inverted` | warnings: usually a sign of a wrong pivot or a fold. `allow 'code'` silences one on purpose. |
| `boundary` | open edges. That's fine for cards and planes, but with `expect closed: true` it's a warning. |
