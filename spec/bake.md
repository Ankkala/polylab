# Baking

A `bake` step ([operations.md](operations.md), "bake") records a job: render the **source**
object onto the UV layout of the **owner faces** of the **target** object, into a texture. This
chapter defines the pixels of that texture. They are a function of the result and, when source
materials have file textures, of those files' bytes, decoded as [files.md](files.md) says. Like
geometry, they are bit-identical on every conforming platform.

The arithmetic is that of [operations.md](operations.md) §1.1 and §1.2: binary64, every formula
evaluated as written, left to right, one rounding per operation, vector formulas per component,
the functions of [numerics.md](numerics.md) (`sqrt`, `sincosd`, `tand`, `pow`, `floor`, `ceil`,
SplitMix64). `⊙` is the componentwise product, `a / n` for a vector and a number divides each
component. Integers are exact.

## 1. Inputs

| symbol | meaning |
| --- | --- |
| W, H | the target texture's declared size in pixels |
| LOW | the target mesh as copied at the bake step; owners: the owner faces, ascending |
| HIGH | the source mesh as copied at the bake step (may be the same object as the target) |
| map | `lit`, `albedo`, `ao`, `normal`, `roughness`, `metallic`, `emission`, `opacity` or `height` |
| L0 | `sun`, unit; `sunColor`, `sky`, `ground` as given |
| α | `sunAngle` in degrees; the bake fails if α ≥ 180 |
| c, r | `cage`, `reach` (meters) |
| n, s | `samples`, `supersample` |
| aoD | `aoDistance` |
| seed | the bake's 64-bit seed (operation seed XOR file seed) |
| floor, padding | as given |

**Materials** are read from the material table at the end of the run (a material may be defined
after the bake step). A face's **color** is its material's color if the material is defined, else
(0.8, 0.8, 0.8); its **emission** is the material's `emit`, else (0, 0, 0). Its **file texture** is
the material's texture when that texture has a `file` and the host supplies the file (§10).
Textures produced by bakes are never read. Metallic and roughness are not used: shading is
diffuse.

**Triangles and normals.** Faces split into triangles as in [output.md](output.md),
"Triangulation". Corner normals are the shading normals of [output.md](output.md) computed on
LOW and on HIGH.

**Derived constants.**

- `m = ceil(n / s²)` rays per sample (integer division rounding up).
- The **source triangles** are those of every HIGH face, faces ascending, each face's triangles
  in triangulation order; triangle i has corners `p0, p1, p2`, corner normals `n0, n1, n2` and,
  when its face has UVs, corner UVs `t0, t1, t2`. `e1 = p1 - p0`, `e2 = p2 - p0`,
  `g_i = norm(cross(e1, e2))`.
- `lo`, `hi`: the componentwise minimum and maximum of all source triangle corners.
  `ext = max(hi.x - lo.x, hi.y - lo.y, hi.z - lo.z)`, `ε = 1e-5 * max'(ext, 1)` (the offset of
  secondary rays from the surface), `z0 = lo.z` (the floor height).

## 2. Samples and ownership

The texture is sampled on a grid of `Ws = W * s` by `Hs = H * s` **samples**. Sample (X, Y) lies
in texel `(floor(X / s), floor(Y / s))` and is that texel's sample `q = (Y mod s) * s + (X mod s)`.
Its position is

    uX = (X + 0.5) / Ws,   vY = (Y + 0.5) / Hs

(the numerators exact, one division each). UVs run u right, v down, (0, 0) at the top-left of
the image, so row 0 is v near 0.

**Owner triangles.** The owner faces in ascending order, each face's triangles in triangulation
order, are the owner triangles. Triangle k has corners `P0, P1, P2`, corner normals
`N0, N1, N2`, UVs `uv0, uv1, uv2` (components u, v). Its UV area is

    D = (u1 - u0) * (v2 - v0) - (v1 - v0) * (u2 - u0)

A triangle with `D == 0` owns nothing. The bake fails if an owner corner's UV component isn't
within ±65536 (or isn't finite).

**Tile offsets.** UVs outside 0..1 repeat the texture. A triangle with UV bounds
`umin..umax`, `vmin..vmax` (minimum and maximum of its three corners) takes the integer offsets
`(i, j)` with `floor(umin) <= i <= floor(umax)` and `floor(vmin) <= j <= floor(vmax)`.

**Candidates** are the pairs (owner triangle, offset), ordered by j ascending, then i ascending,
then owner triangle order. So the first repeat of the owner faces' layout owns the texels it
covers, and a later repeat only fills what earlier ones leave. The bake fails if there are more
than 2^24 candidates.

**Edge function.** For UV points a, b and a position (pu, pv):

    E(a, b) = (b.u - a.u) * (pv - a.v) - (b.v - a.v) * (pu - a.u)        if (a.u, a.v) < (b.u, b.v)
    E(a, b) = -((a.u - b.u) * (pv - b.v) - (a.v - b.v) * (pu - b.u))     otherwise

where `<` is lexicographic. Two triangles sharing an edge evaluate it from the same endpoint, so
they get exactly opposite values and no point on a shared edge is missed.

**Containment.** A candidate (k, i, j) contains sample (X, Y) when, with `pu = uX + i` and
`pv = vY + j`, `E0 = E(uv0, uv1)`, `E1 = E(uv1, uv2)`, `E2 = E(uv2, uv0)`, each negated when
`D < 0`: `E0 >= 0`, `E1 >= 0`, `E2 >= 0` and `S = E0 + E1 + E2 > 0`. Its weights are then
`w0 = E1 / S`, `w1 = E2 / S`, `w2 = E0 / S`.

The **owner** of a sample is the first candidate that contains it. A sample without one is not
owned. A texel is **owned** when at least one of its s² samples is owned.

## 3. The low point

For an owned sample with owner triangle k and weights w:

    P = P0 * w0 + P1 * w1 + P2 * w2
    N = norm(N0 * w0 + N1 * w1 + N2 * w2)

If N is zero it is `gl`. `gl = norm(cross(P1 - P0, P2 - P0))`, or the face normal of the owner face
when that is zero.

## 4. Rays

**Intersection test** of a ray (origin o, direction d) with source triangle i, with
`εb = 2^-30`:

    pv = cross(d, e2);  det = dot(e1, pv)
    no hit if det == 0 (or, front faces only, if not det > 0)
    inv = 1 / det;  tv = o - p0
    u = dot(tv, pv) * inv;   no hit if u < -εb or u > 1 + εb
    qv = cross(tv, e1)
    v = dot(d, qv) * inv;    no hit if v < -εb or u + v > 1 + εb
    t = dot(e2, qv) * inv

A **front face** (det > 0) is seen from the side its normal points to.

- The **nearest hit** within `tmax` is, among the triangles that pass the test (front faces only
  where stated) with `0 <= t <= tmax`, the one with the smallest t; equal t: the lowest i. It
  yields (i, t, u, v, det).
- **visible(o, d, tmax)**: no source triangle passes the test (either facing) with
  `0 <= t <= tmax`.
- "No limit" is `tmax = 1e300`.

The result doesn't depend on how the triangles are searched. An acceleration structure must
find exactly these hits (the reference BVH widens its boxes far beyond rounding error).

**Floor.** When `floor` is true, a ray with `d.z < 0` meets the plane z = z0 at distance
`tf = 0` if `o.z <= z0`, else `tf = (z0 - o.z) / d.z`. Rays with `d.z >= 0` never meet it, and
nothing meets it when `floor` is false. The floor is checked separately from `visible`, where
stated.

**Environment.** `env(d)` is `sky` if `d.z > 0`, else `ground`.

## 5. The surface a sample shades

1. **Bake ray**: `o = P + N * c`, `d = -N`; the nearest front-face hit within `c + r`.
2. Otherwise, the **nearest point**: among the source triangles with `dot(g_i, N) > 0`, the
   closest point (below) to P, with `d2 = len2((p0 + e1 * u + e2 * v) - P)`, if
   `d2 <= (c + r) * (c + r)`; smallest d2, equal d2: lowest i.
3. Otherwise the **low surface** itself.

A source face whose material is animated (`material.animate`) is sampled at time 0: its UVs go
through frame 0's transform (`u' = a·u + b·v + c`, `v' = d·u + e·v + f`, per corner, before
anything below reads them), and frame 0's texture replaces the material's where it gives one.
When frame 0 names a UV layer the face has UVs in, those UVs are the ones transformed.

The surface record is (H, G, S, A, Em, R, M, O, Hm): point, unit geometric normal, shading normal,
base color (linear), emission, roughness, metallic, opacity, material height. From source
triangle i at (u, v), with `w0 = 1 - u - v` and the face's UVs at the hit
`(su, sv) = (t0.u * w0 + t1.u * u + t2.u * v, t0.v * w0 + t1.v * u + t2.v * v)`:

    H = p0 + e1 * u + e2 * v,  G = g_i,  S = norm(n0 * w0 + n1 * u + n2 * v)  (G if zero)
    A = color ⊙ tex(su, sv)  (just color without a file texture or UVs),  Em = emission
    R, M = the material's roughness and metallic,  Hm = 0
    O = the texture's alpha at (su, sv) (bilinear like tex) for a material with a file texture and
        alpha 'cutout' or 'blend', else 1

From the low surface: `H = P`, `G = gl`, `S = N`, A from the owner face's color and file texture
at `(pu, pv)`, Em its emission, R and M its material's, `O = 1`, `Hm = 0`.

**Corner colors.** For a face with *has-color* (model.md), the corner colors interpolated at the
hit, `vc = c0 * w0 + c1 * u + c2 * v` per component (the owner triangle's corners at P's
barycentrics for the low surface), then multiply the record: `A = A ⊙ vc.rgb`, `O = O * vc.a`,
after everything else above and below (texture, material file). The one-bounce light of `lit`
multiplies its albedo the same way. Faces without colors are left as they are.

**Material files.** A source face with UVs whose material is a material file
([materials.md](materials.md)) takes its values from the file's channels instead: A = baseColor,
Em = emission, R = roughness, M = metallic, O = opacity, Hm = height, each looked up at (su, sv)
in tile units by `mat(ch, su, sv, λ)` below (a gray baseColor or emission in all three
components), and its normal map turns S. With the face's interpolated vertex tangent
`Ti = t0 * w0 + t1 * u + t2 * v` and the first corner's sign w ([output.md](output.md), Tangents,
on the source object as it is at the bake step), and `n = norm(mat(normal, su, sv, λ))`:

    T = norm(Ti - S * dot(S, Ti));  B = cross(S, T) * w
    S = norm(T * n.x + B * n.y + S * n.z)      (unchanged if n, T or the result is zero)

A bake reads only the channels its map uses: lit baseColor, normal and emission; albedo
baseColor; ao and normal the normal; the others their own channel.

**Pyramid.** Each such material is evaluated on its reference grid (w0 × h0, [materials.md](materials.md)
§3). Level k + 1 of a channel is `floor(w_k / 2) × floor(h_k / 2)` (each at least 1), down to 1 × 1:
first along x, texel i of the new width W averages the old row over the box `[x0, x1)`,
`x0 = i·w / W`, `x1 = (i + 1)·w / W`: `Σ_k (min(k + 1, x1) − max(k, x0))·v_k / (w / W)` for k from
`floor(x0)` while `k < w` and `k < x1`, ascending; rounded to binary32. Then along y the same way.
The boxes tile the level exactly, so every level repeats like the tile.

**Footprint.** The sample's size on the low surface is `F = max(|tu| / (W·s), |tv| / (H·s))`
meters, with `tu`, `tv` the owner triangle's dP/du and dP/dv (as in Tangents, [output.md](output.md):
`su`, `sv` there), W × H the bake texture and s its supersample. On the source triangle, with
its own `lu = |dP/du|`, `lv = |dP/dv|` (meters per UV unit; when either is 0, λ = 0):

    x = max(F * w0 / lu, F * h0 / lv);  λ = log(x) / log(2) if x > 1, else 0

`mat(ch, u, v, λ)`: for `λ <= 0` (or not finite) the bilinear lookup of level 0; for
`λ >= L − 1` (L levels) that of the last level; otherwise `a + (b − a)·(λ − l)` with a, b the
lookups of levels `l = floor(λ)` and l + 1. A level's bilinear lookup is `tex` above on its
values, without color conversion. The one-bounce light of `lit` looks material files up at λ = 0.

**Closest point** of triangle i to p (Ericson, *Real-Time Collision Detection* §5.1.5), as
barycentrics (u, v):

    ap = p - p0;  bp = ap - e1;  cp = ap - e2
    d1 = dot(e1, ap);  d2 = dot(e2, ap);     if d1 <= 0 and d2 <= 0:        (0, 0)
    d3 = dot(e1, bp);  d4 = dot(e2, bp);     if d3 >= 0 and d4 <= d3:       (1, 0)
    vc = d1 * d4 - d3 * d2;                  if vc <= 0 and d1 >= 0 and d3 <= 0:  (d1 / (d1 - d3), 0)
    d5 = dot(e1, cp);  d6 = dot(e2, cp);     if d6 >= 0 and d5 <= d6:       (0, 1)
    vb = d5 * d2 - d1 * d6;                  if vb <= 0 and d2 >= 0 and d6 <= 0:  (0, d2 / (d2 - d6))
    va = d3 * d6 - d5 * d4;                  if va <= 0 and d4 - d3 >= 0 and d5 - d6 >= 0:
                                                 t = (d4 - d3) / ((d4 - d3) + (d5 - d6));  (1 - t, t)
    otherwise:                               (vb / (va + vb + vc), vc / (va + vb + vc))

**Texture lookup** `tex(u, v)` in a w × h image (bilinear, repeating, linear color):

    fu = u - floor(u);  fv = v - floor(v)        (0 if not within 0..1, i.e. u not finite)
    x = fu * w - 0.5;  y = fv * h - 0.5;  x0 = floor(x);  y0 = floor(y);  fx = x - x0;  fy = y - y0
    T(a, b) = the texel at column (a mod w), row (b mod h): its R, G, B samples as linear values
    top = T(x0, y0) * (1 - fx) + T(x0 + 1, y0) * fx
    bot = T(x0, y0 + 1) * (1 - fx) + T(x0 + 1, y0 + 1) * fx
    tex = top * (1 - fy) + bot * fy

Alpha is ignored. A sample's linear value is as the texture's color space says
([files.md](files.md)): `LIN(s / 65535)` for `'srgb'`, `s / 65535` for `'linear'`. (An 8-bit file's
byte k is the sample `257 k`, so its value is `LIN(k / 255)` exactly.)

## 6. Sample sequences

**Shifts.** Each sample draws six 32-bit values from SplitMix64 ([numerics.md](numerics.md) §6),
seeded only from the bake's seed and the sample's identity. With (x, y) its texel and q its index
in the texel, `key = x + 2^16 * y + 2^32 * q` (64-bit):

    seed the generator with key;  h = next()
    seed the generator with seed XOR h
    (a_sun, b_sun, a_sky, b_sky, a_2, b_2) = six times next() >> 32

**Points.** Point j (0 ≤ j < m) with shift (a, b) is

    x1 = (rev(j) XOR a) * 2^-32,   x2 = (sob(j) XOR b) * 2^-32

where `rev(j)` reverses the 32 bits of j, and `sob(j)` is the XOR of `V_k` over the set bits k of
j, with `V_0 = 2^31` and `V_k+1 = V_k XOR (V_k >> 1)` (the first two Sobol dimensions, a
(0, 2)-sequence; the shift keeps its stratification). Both values are exact.

**Frame** of a unit vector n (Duff et al. 2017):

    sg = 1 if n.z >= 0 else -1;  a = -1 / (sg + n.z);  b = n.x * n.y * a
    T = (1 + sg * n.x * n.x * a, sg * b, -sg * n.x)
    B = (b, sg + n.y * n.y * a, -n.y)

**Cosine-weighted direction** about unit n with frame (T, B), from (x1, x2):

    rr = sqrt(x1);  z = sqrt(1 - x1);  (sn, cs) = sincosd(360 * x2)
    d = T * (rr * cs) + B * (rr * sn) + n * z

**Sun direction** from (x1, x2), with (T0, B0) the frame of L0 and `k = tand(α / 2)`:

    rr = sqrt(x1);  (sn, cs) = sincosd(360 * x2)
    Lj = norm(L0 + T0 * (rr * cs * k) + B0 * (rr * sn * k))

## 7. Maps

Each owned sample gets a value V from its surface (H, G, S, A, Em). `o = H + G * ε`. For ray j,
`Lj` is the sun direction of point j with shift (a_sun, b_sun), `dj` the cosine-weighted
direction about S of point j with shift (a_sky, b_sky), and (y1, y2) point j with shift
(a_2, b_2).

**albedo**: `V = A`.

**normal**: the shading normal in the frame of the owner triangle's vertex tangents
([output.md](output.md), Tangents; computed on the target object as it is at the bake step), the
frame a shader rebuilds from the exported tangents. With `(t_k, w_k)` the tangents of the
triangle's corners and `w0` the first corner's sign:

    Ti = t_0 * b0 + t_1 * b1 + t_2 * b2        (b: the sample's barycentric weights)
    Tn = norm(Ti - N * dot(N, Ti));  if zero, the frame's T of N
    Bn = cross(N, Tn) * w0
    V = (dot(S, Tn), dot(S, Bn), dot(S, N))

The image's x axis follows +u (right), y points to −v (**up** in the image), z out of the
surface: the OpenGL/glTF convention ("Y+"). DirectX-style consumers flip green.

**roughness**, **metallic**, **opacity**: `V = (R, R, R)`, `(M, M, M)`, `(O, O, O)`.

**emission**: `V = Em`.

**height**: the source's offset along the low normal plus its material's height,
`h = dot(H - P, N) + Hm`, `V = (h, h, h)`.

**ao**: the fraction of open rays, `V = (open / m, open / m, open / m)`. Ray j is open when
`dot(dj, G) > 0`, the floor isn't met within `tf <= aoD`, and `visible(o, dj, aoD)`.

**lit**: sun, sky, ground, floor and one bounce.

    sunSum = skySum = (0, 0, 0)
    for j = 0 .. m-1:
        ns = dot(S, Lj)
        if ns > 0 and dot(G, Lj) > 0 and the floor isn't met along Lj and visible(o, Lj, no limit):
            sunSum = sunSum + sunColor * ns
        if dot(dj, G) > 0:
            (i, t, u, v, det) = the nearest hit (either facing) along dj, no limit
            if there is a hit and (the floor isn't met or t <= tf):
                if det > 0: skySum = skySum + bounce(i, u, v)          (back faces add nothing)
            else if the floor is met at tf:
                skySum = skySum + floorLight(tf)
            else:
                skySum = skySum + env(dj)
    V = A ⊙ ((sunSum + skySum) / m) + Em

`bounce(i, u, v)`: the surface (Hb, Gb, Sb, Ab, Emb) of source triangle i at (u, v) as in §5,
`ob = Hb + Gb * ε`, `light = (0, 0, 0)`;
if `nb = dot(Sb, Lj) > 0`, `dot(Gb, Lj) > 0`, the floor isn't met along Lj from ob and
`visible(ob, Lj, no limit)`: `light = sunColor * nb`. `d2` is the cosine-weighted direction about
Sb from (y1, y2); if `dot(d2, Gb) > 0` and `visible(ob, d2, no limit)`: `light = light + env(d2)`.
The result is `Ab ⊙ light + Emb`.

`floorLight(tf)`: `f = (o.x + dj.x * tf, o.y + dj.y * tf, z0 + ε)`;
`vs = 1` if `Lj.z > 0` and `visible(f, Lj, no limit)`, else 0; `d3` is the cosine-weighted
direction about (0, 0, 1) from (y1, y2); `vk = 1` if `visible(f, d3, no limit)`, else 0. The
result is `ground ⊙ (wsun * vs + wsky * vk)`, where per channel, with
`sc = sunColor * max(0, L0.z)` and `sk = sky` in that channel, `wsun = sc / (sc + sk)` and
`wsky = sk / (sc + sk)`, or 0 and 1 when `sc + sk` isn't greater than 0. The open floor shines `ground`. Where the
source shades it from the sun or the sky it is darker, and so are the faces that see it.

## 8. Texels

An owned texel's value is `Σ V / cnt` over its owned samples (q ascending, the sum starting from
(0, 0, 0)), cnt their number. Bytes, with
`lin8(x) = 0` if not `x > 0`, `255` if `x >= 1`, else `floor(x * 255 + 0.5)`:

| map | R, G, B |
| --- | --- |
| lit | `srgb8(shoulder(x))` per channel |
| albedo | `srgb8(x)` per channel |
| ao, roughness, metallic, opacity | `lin8(x)` of the first channel, in all three (linear gray) |
| height | `lin8((x − lo) / (hi − lo))` of the first channel, in all three, with the bake's range |
| emission | `srgb8(x)` per channel |
| normal | `n = norm(Σ V)` ((0, 0, 1) if zero), `lin8(n * 0.5 + 0.5)` per channel |

    srgb8(x) = 0 if not x > 0;  255 if x >= 1;
               else lin8(x * 12.92) if x <= 0.0031308, else lin8(1.055 * pow(x, e) - 0.055),  e = 1 / 2.4
    shoulder(x) = x if not x > 0.8;  else t = (x - 0.8) / 0.2;  0.8 + 0.2 * (t / (1 + t))

`shoulder` keeps the lit map linear up to 0.8 and then rolls highlights off smoothly toward 1
(same slope at 0.8), so bright sunlit surfaces keep their shading instead of clipping.

Alpha is 255 for owned texels. Texels that aren't owned are (0, 0, 0, 0) before padding.

## 9. Padding

`padding` rounds of dilation, so filtering and mip-mapping don't pull the empty background into
the islands. Each round looks at the image as it was at the start of the round: every texel with
alpha 0 that has at least one neighbor with alpha 255 among its 8 neighbors
`(x + dx, y + dy)`, dx, dy in {−1, 0, 1} not both 0, coordinates wrapping around the image
(the texture repeats), gets per channel `(sum + floor(nf / 2)) div nf` over those nf neighbors
(integer arithmetic, `div` truncating) and alpha 255. A neighbor position reached twice (images 1
or 2 texels wide) counts twice. Rounds stop early when one changes nothing.

## 10. Library interface (informative)

`plob_bake_begin` prepares a bake and fetches, through the host the result was run with
([files.md](files.md)), each file texture the bake reads: the file textures of the materials of
HIGH faces that have UVs and of the owner faces, ascending by texture index, once each. It decodes
them itself; their own size is used, whatever size the texture declares. Without a host, file
textures are not applied (as if the material had none). A file the host can't supply or that
isn't a valid PNG, an owner UV beyond ±65536, too many candidates or α ≥ 180 make
`plob_bake_begin` fail.

`plob_bake_rows` computes whole rows. Each row depends only on its own coordinates and the
prepared data, so calls for disjoint ranges may run on different threads, and the bytes are the
same however rows are split. `plob_bake_end` pads and writes the RGBA8 image. Rows never computed
stay empty (alpha 0) before padding.

The reference engine prints a hash of every byte it bakes in `tests/unit/test_bake.c`. The same
hash comes out on arm64 and x86-64, at -O0 through -O3.
