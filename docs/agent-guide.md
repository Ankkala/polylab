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
5. `plob check model.plob` lists what is wrong with the finished model, with line numbers. It exits non-zero
   on errors. A warning a later step resolved isn't listed (`--resolved` does).
6. When it's done, `plob unused model.plob` lists the steps it would be the same without: painted
   or mapped again later, a tag its faces have already, a selection nothing uses. Take them out,
   but for steps that do nothing only with today's constants (`align z: H + 1` on what stands
   there already).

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
  `duplicate` + `move`, `mirror` or `array`. Lists are computed with `map`, faces too (`add.faces`).
- Built-ins: `abs sqrt hypot min max floor ceil round trunc sign pow exp log sind cosd tand
  asind acosd atand atan2d clamp lerp len length dot cross normalize dist range map concat srgb rgb
  PI`. Colors are linear: `srgb(0.5)` and `rgb('#9b4a36')` convert screen values.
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
| faces facing a direction | `select.faces '+z'`, `select.faces ['+z', '-z']` (within 5°; `tol:` changes it) |
| by position or shape | `select.faces where: f => abs(f.x) > 0.18 and f.z < 0.1` |
| a part you named earlier | `select.tagged 'turret'`, or `tag: 'turret'` inside a query; several: `['turret', 'gun']` |
| what the last operation made, after moving, scaling or mapping it too | `select.last 'sides'` (extrude), `'ring'`/`'inner'` (inset), `'edges'` (loopCut), `'bevel'`, `'inner'`/`'rim'` (solidify) |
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
| `add.cube size:, at:, divisions:, tag:, material:` | also `add.plane`, `add.grid`, `add.cylinder` (segments, radius, depth, cap, axis), `add.cone`, `add.uvSphere`, `add.quadSphere`, `add.torus`, `add.circle` (a loose ring to extrude or fill), `add.face [p0, p1, p2, ...]` (one face through given corners, as F makes in Blender: cards and plates), `add.faces map(range(8), k => side(k))` (many, computed) |
| `loopCut x: [..]` / `y:` / `z:` | cut every quad ring crossing those planes, exactly on them. `near:` picks one ring, `selected: true` cuts only the selected parts. `loopCut near: p, cuts: 3` spaces cuts evenly. |
| `extrude d` | selected faces along their region normal. `mode: 'individual'` per face, `mode: 'normals'` keeps an even thickness. `extrude [x, y, z]` extrudes by a vector (also border or loose edges). A tower, a tube or a hull is one outline extruded, scaled, extruded on; `collapse` the last end for a point. |
| `inset t, depth:` | inner faces stay selected, their picture and paint in place. `individual: true` insets each face separately. |
| `bevel w, segments:, angle:` | selected edges (a face selection uses all its edges). `angle: 30` bevels only edges sharper than 30°, the usual chamfer for a whole part. |
| `move [x,y,z]`, `scale s \| [sx,sy,sz]`, `rotate axis, deg` | `move z: -1.5`, `scale x: 0.5`, `rotate z: 90` for single axes. `pivot: 'median' \| 'bounds' \| 'origin' \| 'individual' \| 'cursor' \| [x,y,z]`. `falloff: r` gives proportional editing. |
| `align z: 0` | set coordinates, e.g. flatten feet onto the floor |
| `moveTo [x, y, z]` | the selection to a point |
| `drag p, q` | a corner from where it is to where it goes: the vertices nearest p (of the selected vertices if vertices are selected, else of all) to q. The way to bend, dent or skew what is modeled straight, one corner after another. Corners that go together are one `move` or `align` with `near:`, which takes the vertices nearest points instead of the selected ones: `move z: -0.5, near: [p0, p1]`, `align y: 2, near: [p0, p1]` |
| `snap 0.1` | the selected vertices to the nearest grid point: a turned box or a ring on round numbers. `round: 'zero'` drops the rest instead, as old tools did |
| `symmetry 'x'` ... `symmetry 'none'` | mirror editing on and off. While on, transforms (`move`, `scale`, `rotate`, `align`, `snap`, `push`, `twist`, ...) of one side of a symmetric model also move the other side, mirrored across x = 0 (`at:` moves the plane, for `mirror` and `uv.mirror` too), and UV mapping (`uv.set`, `uv.fit`, `uv.unwrap`, ...) of one side maps the other side's faces with the same texels, mirrored; `material`, `paint`, `smooth`/`flat` and the edge marks (`markSharp`, `markSeam`, `crease`) do the same to the other side, and `merge` of one side's vertices merges their mirror images at the mirrored position. Other topology operations (`extrude`, `connect`, `poke`, ...) work on what's selected: select both sides. Tags don't mirror. Vertices on the plane stay on it. Separate parts that are mirror images of each other (one copied across with `mirror`) are each other's mirror side, even where they lie on another part or meet on the plane, and a two-sided plate's underside pairs with the mirrored plate's underside. Renders show the plane in cyan. |
| `mirror 'x'` | everything, or `selected: true` for the selected parts. Vertices on the plane are shared. |
| `symmetrize '-x'` | makes the other half the mirror image of the half named (Blender's Symmetrize): its shape, pictures, colors, materials, tags and edge marks, whatever was there. A face across the middle that is symmetric already stays whole with its picture, any other is cut in the middle. For a model edited on one side only, or a mirrored version of one whose sides differ. `at:` moves the plane, `selected: true` takes the selected parts alone. |
| `array count:, offset:, rotate: { axis:, degrees:, pivot: }` | copies of the selected faces |
| `bridge` | two selected face regions (removed and tunnelled) or two edge loops |
| `collapse` | each connected group of the selection into its center: the two short edges of an extruded top become the ends of a hipped roof's ridge |
| `delete`, `dissolve`, `merge`, `weld`, `fill`, `gridFill`, `duplicate`, `flip` | `fill` makes a face of what is selected (Blender's F): a hole's rim (`select.loop near:` a point of it), a border's edges and the gap between their ends, or any three or more vertices: `select.verts near: [p0, p1, p2]` then `fill` |
| `connect near: [p, q]` | split the faces between two of their corners (Blender's J): the way to crease a face from corner to corner, or to pick which diagonal a quad is split along, keeping its UVs. Without `near:`, between the two selected vertices |
| `knife [p0, p1, ...]` | cut the faces along a line from point to point (Blender's K, from the first click to Enter), the way to draw a break, a doorway's outline or a road on a wall or the ground. It starts and ends at a corner or on an edge (which gets a corner there), bends at points inside a face and crosses the edges between them by itself. The next line can start at its points: a plan inside a face is a line from an edge round part of it and out to an edge, then one for the rest. `selected: true` cuts only the selected faces, and they stay selected for the next line. The picture stays where it was. Often another tool says it better: `connect` from corner to corner, `loopCut` right round, `bisect` across the selected faces, `inset` for an outline at an even distance |
| `select.edges ...` then `subdivide` | cut corners into the selected edges (`cuts:` per edge; the faces on them keep the new corners as n-gons) and select them, to move them where a corner belongs; `connect` then splits the faces at them. With faces selected, `subdivide` grid-splits quads instead |
| `rotateEdge` | turn each selected edge between its two faces to the next corners (Blender's Rotate Edge): two triangles swap their shared diagonal, so a fan around a `poke` center can be laid out another way without dissolving into a folded polygon |
| `split` | disconnect the selected faces from the rest where they are (Blender's Y), to move a part away from what it was cut from; `weld` joins it again where it still meets the rest |
| `subdivide cuts:`, `subsurf levels`, `solidify t`, `bisect z: 0, clear: 'inner'`, `spin`, `circularize` | `subdivide` splits quads into grids and triangles into smaller ones. `solidify` is also the way to make a prism from a profile face (a side drawn as polygons): it keeps the face, adds a copy at the other side and the rim between them, all connected |
| `twist`, `taper`, `bend` | deform the selection along an axis |
| `material 'name'`, `material.define 'name', color: [r, g, b]` | |
| `paint [r, g, b], alpha:`, `paint each: [...]` | corner colors (linear; a number is a gray), multiplying the material's color and texture: with faces selected each face is one flat color; with vertices selected they are colored on every face around them, blending across. `each:` gives every selected face (or vertex) its own. `near: [p0, p1, ...]` paints only the faces nearest the points, with `each:` in the points' order. Painting comes after the topology, like UV mapping: what drops UVs drops colors. |
| `tag 'name'`, `smooth angle: 35`, `flat`, `markSharp` | |
| `fan along: [[p, q], ...]`, `fan`, `fan from: [x, y, z]`, `fan corner: 1` | how a face is triangulated, without cutting it: along the diagonals given as lines from corner to corner, or as the fan from its first corner (or from the one at that point, or that many further on, for many faces at once; a list has a number for each), so which diagonal a quad is split along. It shows where the quad isn't flat or its picture isn't an affine image of it. `fan false` goes back to the shape's own. |
| `marker 'name', at: [x, y, z], dir: '-y'` | attachment points for the game: turret pivots, muzzles, exhausts. `props: { rate: 15, size: [4.5, 2] }` puts data there for the game to read: what an emitter emits, a light's color |
| `expect closed: true, maxTris: 2000` | checks on the finished model |

## Habits that work

- **Block out with loop cuts.** Put an edge wherever a later part needs one, then select by
  position. `loopCut x: [-lx, lx]` on a slab gives you corner squares to extrude legs from.
- **Tag every part when you add it** (`tag: 'leg'`), and use `v.has('leg')` / `f.has('leg')`
  in predicates. Tags survive extrudes, bevels, mirrors and arrays.
- **Model one, then copy.** Build one wheel, then `array` it. Build the left half, then
  `mirror 'x'`.
- **Edit symmetric shapes once.** Don't select the right side, move it, then select the left side
  and move it the other way. Turn mirror editing on, as a modeler would, and edit one side:

  ```
  symmetry 'x'
  select.verts where: v => v.x > 0 and v.z > 1, expect: 2
  align x: 2.4                      # the left side goes to -2.4
  ```

  It maps UVs the same way: with it on, map the right side and the left side shares those
  texels, mirrored; `material`, `paint`, shading and edge marks apply to both sides alike. Turn
  it off (`symmetry 'none'`) before asymmetric edits, or to map or paint the two sides
  differently (a texture that must read the right way round on both sides, one side lit darker).
  Unlike modeling a half and mirroring it, it adds no edges along the center line.
- **Symmetric parts first, then the rest.** Model and map every symmetric part with `symmetry` on,
  each on its own plane (`at:`), then turn it off once and do everything that isn't symmetric at
  the end: an antenna, a hatch off the middle, lettering. Turning it off and on in the middle of a
  part makes the file hard to follow.
- **Watch for corners on straight edges.** A cut that ends at a neighbouring face leaves that face
  a corner in the middle of a straight edge, which triangulates into slivers. `plob check` doesn't
  report it. To find most of them, `select.faces where: f => f.sides > 4, allowEmpty: true` and
  render. Ways to avoid it: run the cut on across the neighbours, make an outline inside a face
  with `inset`, or make the part a separate piece standing on the other. Which is best depends on
  the model: one body stays closed, and shades and subdivides across the join; separate pieces can
  be simpler when the outlines have little in common.
- **One move a step.** A step is what a person does with one tool before taking the next: one cut, one corner
  pulled, one side moved. The list of steps then shows how the model came to be, and any of them can be changed.
- **Data for many faces at once.** Where every face has its own picture or shade, keep them in lists, in
  the order the faces were made (the walls of an extrusion follow its outline: `select.last 'sides'`),
  and give them in one step: `uv.fit pixels: [...]`, `uv.reset pixels: [...]`, `paint each: [...]`,
  `add.faces [...]`. An `expect:` before it keeps the lists and the faces together. A landscape is a flat grid,
  mapped, then pulled up point by point (`drag`); its UVs stay as they were.
- **Map early where it helps.** Cuts keep the picture where it is, and the colors: `subdivide`, `loopCut`,
  `bisect`, `connect`, `poke`, `triangulate`, `subsurf`, `dissolve` (faces mapped as one) and the merges; an
  extruded face keeps its own. The faces a step adds (an extrusion's sides, a bevel's strips, an inset's ring and
  the face inside it) have none until they're mapped.
- **Bevel last**, with `angle: 30` on a whole tagged part. Bevels multiply the face count and
  make later selections harder.
- **Name the intent in comments** above each block. People read the file as a recipe.

## Textures and baking: the steps

```
texture 'page', file: 'page.png', size: [256, 256]      # an image next to the model
texture 'wallTile', size: [128, 256], tile: [1, 2.4]     # no file: a bake target, 1 m x 2.4 m per repeat
material.define 'hull', texture: 'page'                  # color defaults to white with a texture
material.define 'mg', texture: 'page', alpha: 'cutout'   # see-through where the texture is
material.define 'fire', texture: 'page', alpha: 'add'     # additive: adds its color, black adds nothing
material.animate 'fire', pixels: true, frames: [         # a looping flipbook over the texture page
    { duration: 0.1 }, { duration: 0.1, offset: [32, 0] }, { duration: 0.1, offset: [64, 0] }]
object 'high', from: 'low', export: false                # a second mesh: here a copy to add detail to
object 'hull', from: ['body', 'turret'], export: false   # copies of several in one mesh: a collision shape, say
object 'low'                                             # switch back
```

| operation | |
| --- | --- |
| `uv.fit pixels: [x0, y0, x1, y1]` | the selected faces, projected flat, fill that rectangle of the texture (`rect:` in 0..1 units; values past 1 repeat the texture). `rotate: 90`, `flip: 'u'` when the image is turned. `individual: true` maps each face onto it by itself: four walls in one picture, each upright. The way to place a polygon on a texture page. `x0 > x1` mirrors it. A list has a rectangle for each selected face: `uv.fit pixels: [[41, 85, 102, 182], [123, 85, 186, 182], ...]` maps the walls of an extruded house in one step. `near: [p0, p1, ...]` gives them to the faces nearest those points instead: walls by where they stand (`uv.reset` too). |
| `uv.set at: [p0, p1, p2, p3], pixels: [[x, y], ...]` | map the faces the way a reference polygon (its 3 to 16 corners `at` and their pixels) is mapped. Faces cut differently still line up, exact at the corners. For remaking models from existing UV data; with `fan: true` the face also starts at the polygon's first corner and is triangulated from it, as an engine that draws polygons as fans does: the exact original, still one face. |
| `uv.corners at: [p0, p1, ...], pixels: [[x, y], ...]` | texels for points: every selected face's corner at one of them gets its own, so a roof of many slopes or a heap of rubble is one picture, one texel per corner. Corners at none keep theirs: the way to move a few |
| `uv.reset pixels: [[x, y], ...]` | every selected face shows the same picture, corner by corner from its first corner (Blender's Reset UVs): an effect laid over a whole model. `[x0, y0, x1, y1]` is a rectangle's outline, for walls that aren't rectangles themselves (`uv.fit` keeps the proportions of what it's laid on). A list gives each selected face a picture of its own. |
| `uv.layer 'name'` | the UV layer (a UV map) the UV operations write from now on; `uv.layer 'default'` goes back. Other operations carry every layer. For flipbooks that move each corner on its own (an old game's animation lists the polygon's corners on the page per frame): one layer per frame, and frames with `uv: 'name'`. |
| `uv.flipbook 'f', pixels: [outline0, outline1, ...]` | such a flipbook's layers at once: map the faces as frame 0 shows them, and each corner, found in outline0 by its UV, takes the same point of each later outline into layers `f1`, `f2`, ... (select every face that shows the flipbook, both sides). `layers: ['a', 'b', ...]` names them instead: flipbooks that show the same pictures from different first frames can share layers, each written from its own first outline |
| `material.animate 'name', scroll: [u, v]` or `frames: [...]` | animate a material's UVs: a scroll (UV units per second), or a looping flipbook whose frames have a `duration` (seconds) and an `offset`, `scale`, `rotate` (degrees) or `matrix: [[a, b, c], [d, e, f]]`, or each an `outline` (the frame's polygon on the page: the map from frame 0's outline is the frame; for a quad turned on the page, say), and optionally another `texture` and `uv` layer. `pixels: true` gives offsets in the texture's pixels. Map the faces as frame 0 shows them; renders and bakes show frame 0. Build frame lists with `map(range(12), k => { duration: 0.08, offset: [0, 2 * k] })`, and join lists with `concat(a, b)`. |
| `material.import 'pages.plob'` | another model's materials with their textures and animations, no geometry (`names: [...]` for some of them): texture pages and effects that several models share, defined once |
| `uv.box`, `uv.planar`, `uv.cylinder` | world-space projections, one repeat per `tile` meters: for tiling textures |
| `uv.unwrap angle: 45, margin: 2` | cut the faces into flat charts and pack them without overlap: the layout for a bake |
| `uv.mirror 'x'` | the selected faces take the UVs of their mirror images, so both halves share texels |
| `uv.pack`, `uv.move`, `uv.scale`, `uv.rotate` | repack islands (mirrored and copied ones stay shared), or nudge UVs. `uv.move pixels: [-1, 0], where: p => p.x == 191` moves only the corners there on the texture. `uv.rotate 90, individual: true` turns every face's picture in place (`pivot: 'bounds'` all of them as one); without either they turn about the page's corner |
| `uv.snap` | UVs to whole pixels of the texture (`pixels: 8` to every eighth), after a cut or a poke put a corner between them |
| `bake 'wallTile', from: 'high'` | render object `high` onto the selected faces' UVs. `map: 'lit'` (default: sun, sky, ground, a floor and one bounce), `'albedo'`, `'ao'`, `'normal'`, and from the source's materials `'roughness'`, `'metallic'`, `'emission'`, `'opacity'`, `'height'` (offset from the low surface plus the material's height, written over `range: [lo, hi]` m); `sun:`, `cage:` and `reach:` (how far from the low surface rays look for the high one) |

Recipes:

- **Remaking a model from a texture atlas:** one `uv.fit pixels:` per polygon group, or
  `uv.set` with the original polygon's corners and pixels. Find the rectangles with `plob uv`.
- **High to low bake:** model `low`, unwrap it, `object 'high', from: 'low', export: false`, add
  detail to `high` (inset, extrude, materials), switch back to `low`, select the faces that own
  the texture, `bake`. Give `high` its own plain materials first: a face of the copy left in
  `low`'s textured material bakes as plain white. Keep `high` close to `low`'s surface; raise `cage`/`reach` when detail
  stands out or sinks in further than 0.1 m.
- **Symmetry:** unwrap the right half (`where: f => f.x > -0.001`), then select the left half and
  `uv.mirror 'x'`. Bake with only the right half selected. Copies made after UVs exist (`mirror`,
  `array`, `duplicate`) keep their UVs and share the texels too.
- **Animated textures** (a flickering light, an explosion, water): map the faces to frame 0's
  region of the texture page, then `material.animate ... pixels: true` with one frame per image,
  each `offset` the pixels from frame 0's region to that frame's. Frames of different sizes or
  turned differently take `scale` / `rotate`, or the exact `matrix` (pixel to pixel). When you
  have each frame's corners on the page (an old game's flipbook), give each frame its `outline`
  if the outlines are one shape moved, turned or scaled (the map from frame 0's is computed),
  else make a UV layer per frame with `uv.flipbook`. A texture that flows (a conveyor, a river)
  is a `scroll`.
- **Repeating tiles:** declare the tile texture with `tile:` and give each wall
  `uv.fit rect: [0, 0, N, 1]` to repeat it N times. Bake with one wall as the owner: the first repeat of
  its UVs owns the texels, later repeats only fill what it leaves.

## Textures and baking: the tools

These are the commands you check textured work with.

- **UV conventions.** u goes right, v goes **down**, (0, 0) is the image's top-left corner, so
  pixel x = u * width and y = v * height, as in an image editor. A face mapped with `uv.fit` or a
  projection reads upright and unmirrored seen from outside. Outside 0..1 the texture repeats.
- **`plob uv model.plob`** writes `out/model.uv.png`: one panel per texture the current object
  uses, the image with rulers and a grid in texture pixels (the units of
  `uv.fit pixels: [x0, y0, x1, y1]`, which need `size:` on the texture), every face's UV outline,
  selected faces filled red with their pixel rectangle in the panel header, and faces whose UVs
  overlap others (mirrored or reused texture space) tinted blue and labelled `shared`. Islands are
  labelled with their tag and normal direction (`hull +x`). Faces that repeat the texture are
  listed under the panel. It also prints every island's pixel rectangle as text. The loop:
  find the region you want in the sheet, read its pixel rectangle off the rulers, select the faces,
  `uv.fit pixels: [...]`, run `plob uv` again. `--at N` shows the state after step N.
- **`plob render`** draws textures: file textures are read relative to the model file. Selected
  faces stay in the selection colour even when textured, so end with `select.none` to see the
  textures everywhere. A **gray checker** is a bake target that hasn't been baked yet, a **magenta
  checker** a missing or unreadable file; the footer says which, and also notes faces of a
  textured material that have no UVs and images whose size differs from the declared `size:`.
  `--untextured` draws material colours only. Only the current object (the one the last step
  worked on) is drawn; `--all` adds the other exported objects.
- **Cutouts.** Materials with `alpha: 'cutout'` drop texels with alpha below 0.5 (`'blend'`
  mixes by alpha; `'add'` adds the texture's color to what is behind, for glows and fire: `plob
  render` approximates it by dropping dark texels, the Studio and engines add). A palette PNG
  that marks holes with a colour instead of transparency (old games' texture pages) declares the
  index: `texture 'page', file: 'page.png', key: 0`.
- **`plob bake model.plob [--threads N] [-o DIR]`** runs every `bake` step in order and writes
  texture T to **`out/bake/` at the top of the repository**, under the model's own path:
  `models/house.plob` -> `out/bake/models/house.T.png` (outside a repository, `out/bake/` next to
  the model; `-o DIR` writes `DIR/house.T.png` instead). Baked textures are build outputs, like
  renders: don't commit them, the `.plob` is the source. `plob render`, `plob uv`, `plob export`
  and the Studio read them from there. Run it again after changing the source object, the
  target's UVs or the bake step. It uses every CPU by default and gives the same pixels with any
  thread count.
- **`plob export model.plob -o model.glb`** writes the exported objects (not `export: false` ones)
  with UVs, their textures embedded and cutouts as alpha masks. `.obj` writes `vt` and an MTL whose
  `map_Kd` points at the image files. Animated materials go to glTF as texture transforms and a
  looping animation per material (`KHR_texture_transform`, `KHR_animation_pointer`), with the
  whole animation in the material's `extras.plob_uv_animation` (texture switches and shears only
  there); OBJ gets frame 0.
- In **Polylab Studio**, `T` toggles textures and `O` shows the other objects as they are, as
  ghosts or not at all. Animated materials play.
  Textures reload when their files change, so a re-bake shows up by itself.

## Materials

A `.plobmat` file is a tiling PBR material written as a node graph, one `let` per node. Its fields
are images over one tile, in meters, evaluated by `plob mat` into channel maps (the whole language
is in spec/materials.md; examples in `models/materials/`):

```
plobmat 0.1
graph 'red_brick', tile: [2, 1.2], texel: 0.001, height: [-0.006, 0.012]
param age = 0.3, range: [0, 1]                    # users of the file can override params

let b      = pattern.bricks(columns: 8, rows: 16, mortar: 0.01, bevel: 0.004)
let tone   = gradient(random(b.id, seed: 2), [rgb('#6b2d22'), rgb('#9b4a36'), rgb('#7a3426')])
let grime  = levels(noise.fbm(size: 0.4, seed: 4), lo: 0.45, hi: 0.8) * age
let height = b.height * 0.012

output baseColor: mix(mix(tone, rgb('#8a8478'), b.mortar), rgb('#3b3a33'), grime * 0.6),
       height: height, roughness: mix(0.82, 0.95, b.mortar),
       ao: ao.fromHeight(height, radius: 0.02)
```

- **Fields** are gray (1 component), vectors (2) or colors (3, linear: write sRGB colors as
  `rgb('#hex')`). Arithmetic, `min`, `max`, `clamp`, `lerp`, `abs`, `pow`, `sind`... work on them
  per texel; `a < b` gives a 0/1 mask. `pos.x`, `pos.y` are the coordinates in meters.
- **Generators** take `size:` in meters and repeat seamlessly: `noise.value`, `noise.perlin`,
  `noise.fbm` (`octaves:`, `gain:`), `noise.white`, `noise.cells` (a record: `.distance`, `.edge`,
  `.id`), `pattern.bricks`, `pattern.tiles`, `pattern.planks` (records: `.height`, `.mortar`,
  `.edge`, `.id`, `.x`, `.y`), `pattern.gradient`. **Give every generator its own seed**; two of
  one kind with one seed make the same pattern (the `seed` warning).
- **Per-piece variation**: `random(b.id, seed: s)` gives each brick, tile or cell its own value
  in 0..1; feed it to `gradient(t, [colors])` or use it as an offset.
- **Shaping**: `levels(f, lo:, hi:, gamma:, outLo:, outHi:)` remaps (a threshold is a narrow
  `lo..hi`), `curve(f, [[x, y], ...])`, `mix(a, b, t)`, `blend(a, b, mode: 'overlay')`, `invert`.
- **Space**: `warp(f, dx:, dy:, amount:)` displaces by two gray fields (0.5 is no move),
  `tile(f, [nx, ny])` repeats f nx by ny times in the tile (squeeze noise across to make
  streaks), `transform(f, offset:, rotate: 90, scale: 2)`, `sample(f, x, y)`.
- **Height is in meters**, written over the graph's `height: [lo, hi]` range: keep it inside.
  The normal map comes from the height unless you output one. `blur(f, radius)`,
  `normal.fromHeight(h, strength:)` and `ao.fromHeight(h, radius:)` work on the texel grid.
- **`image('scan.png', space: 'srgb')`** brings in a picture, stretched over the tile.

The loop: `plob mat check FILE` (diagnostics, the channels, params and nodes), then
**`plob mat render FILE`**, which writes `out/mat/NAME.png`: the material at its real size on a
1 m cube and a 1 m sphere, 2 x 2 tiles (seams and repetition), 30 cm of wall under raking light
(relief, normal direction), a floor to the horizon (gloss, filtering), and the maps. Look at it,
adjust, repeat. Things to check:

- **Scale**: count bricks or planks across the 1 m cube; the header gives the tile size.
- **Relief direction**: everything is lit from the upper left, so raised edges facing up and left
  are bright. If the bevels look inverted, the height is negated.
- **Seams**: the tiles panel dashes the tile edges; nothing should line up with them.
- **Albedo**: the tiles panel shows base color under flat light; real materials stay roughly in
  sRGB 0.2..0.95 (charcoal 0.2, brick 0.35..0.6, concrete 0.5..0.7, fresh snow 0.95).

`--node NAME` shows one `let` (or a generator's output, `b.mortar`) instead, the way
`plob render --at` shows one step; `--param age=0.9` tries a parameter value without editing the
file. `plob mat export FILE` writes the maps (`out/mat/NAME.CHANNEL.png`, `-r 2048` for a size),
and `plob mat hash` prints the hash the conformance suite pins. `--view raking` (or cube, sphere,
tiles, grazing, maps) draws one view larger. People look at materials in
`plob-studio FILE.plobmat`, which follows the file as you change it.

**Using a material in a model** (`models/wall.plob`):

```
material.define 'brick', from: 'materials/red_brick.plobmat', params: { age: 0.45 }
select.faces tag: 'walls'
material 'brick'
uv.box                 # world-space UVs: the material's tile (2 m x 1.2 m) sets the repeat
```

The path is relative to the model. `params:` sets the file's `param`s for this model (two
`material.define`s of one file with different params are two materials). Use world-space
projections (`uv.box`, `uv.planar`, `uv.cylinder`) so the material shows at its real size;
`plob render` and Studio draw it, `plob export` writes its maps (glTF: base color, normal,
occlusion-roughness-metallic, with tangents). A bake from a high object in material files
samples them with filtering, so a low-poly atlas can carry brick, its normals and roughness.

## Scenes: props, imports and instances

A model can use other models (paths relative to the file, see `tests/conformance/scene.plob`):

```
instance 'crate_1', of: 'props/crate.plob', at: [2, 0, 0]               # placed, not copied
instance 'crate_2', of: 'props/crate.plob', at: [3.2, 0, 0], params: { size: 0.8 }
rotate 'z', 15                                     # an instance moves as a whole
object 'cart', import: 'props/cart.plob', at: [0, 4, 0], prefix: 'cart_'   # copied in, editable
object 'wheel', import: 'props/cart.plob#wheel'                          # one object of it
object 'collision', import: 'props/cart.plob#collision', export: false   # a helper of it, a helper here too
```

- **Instance** when the prop stays a prop: a crate in a level. It is an object with a transform;
  `move`, `rotate`, `scale` and `moveTo` move it (pivot `'median'` is its origin, `'bounds'` its
  middle), and anything that edits geometry is an error (`instance`). Fix the prop's file and
  every scene that places it gets the fix. Exports write instances as glTF nodes that share the
  prop's meshes.
- **Import** when you want to change the copy: it becomes this file's geometry, placed by `at`,
  `rotate`, `scale`. Its materials and textures come along; `prefix:` renames them when the names
  clash with this file's (`redefined`). Markers come along (a nested instance's as
  `lower.top`), and the copied faces are left selected. Helpers (`export: false`) stay behind unless
  you import them by name.
- **Variants** of a model (the same vehicle standing still, firing, wrecked) import it and change what
  differs: `object 'tank', import: 'tank.plob'`, then select by material or tag and assign another
  material, delete or move parts, or import a shared effect next to it. A fix to the model reaches all of
  them, and a face mapped with `fan: true` stays whole for the variant to map again.
- **Params** make one prop file serve many variants: `param size = 0.6, range: [0.3, 1.2]` at
  the top of the prop, `params: { size: 0.8 }` where it's used. Each set of params is its own
  asset; the prop runs once per set however often it is placed.
- Markers belong to the object that was current when they were made (`marker 'socket', at: ...`
  after `object 'turret'`), so placing a prop places its attachment points too.
- `plob check` lists the instances; `plob render` draws them (in their materials' plain colors);
  `plob deps` lists every file a scene uses, nested.

## Diagnostics you'll meet

| code | meaning, and what to do |
| --- | --- |
| `expect` | your selection count changed: look at the render, fix the predicate |
| `empty-selection` | nothing matched: check positions against the grids |
| `unknown-option` | misspelled option. The message suggests the right one. |
| `instance` | the current object is an instance: switch to a mesh object (`object 'main'`), or import the model to edit it |
| `reference` | the model a step imports or places has an error: the message gives its file and line |
| `topology` | the operation can't work on this selection (e.g. a loop cut whose ring leaves the plane: use `near:` or `selected: true`) |
| `non-manifold-edge`, `flipped`, `zero-area` | the step broke the mesh. Undo the idea or change the selection. |
| `non-planar`, `coincident`, `bowtie`, `inverted`, `self-intersection` | warnings: usually a sign of a wrong pivot or a fold. `allow 'code'` silences one on purpose. |
| `overlap` | a warning: faces lie over others in the same plane and flicker (z-fighting). Move one a millimeter off, or cut the lower one away. The same triangle twice doesn't count, such as a glow made with `duplicate` |
| `bake-untextured` | faces of the bake's source are in a textured material whose texture the bake can't use (no UVs, or a texture without a file, such as a bake target), so they bake as the plain material color: white by default. Usually the detail object kept the low object's materials: give it its own. |
| `asymmetric` | with mirror editing on, a transform moved vertices that have no mirror image: the mesh isn't symmetric there, so they moved alone. Turn it off for asymmetric parts. |
| `boundary` | open edges. That's fine for cards and planes, but with `expect closed: true` it's a warning. |
