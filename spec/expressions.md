# Expressions

Expressions compute the arguments of operations. Values never depend on the geometry, except
inside predicates: functions that operations call on mesh elements (`where: f => f.z > 0`).
Every `let` and every operation argument is evaluated once, at load time, before any step runs.
A type error in an argument is a load error.

## Values

| kind | notes |
| --- | --- |
| number | a finite binary64. Any operation whose result would be NaN or ±infinity is the error `domain`. A result of −0 becomes +0. |
| boolean | `true`, `false` |
| string | a sequence of bytes |
| list | `[a, b, ...]`, any kinds. A list of 3 numbers is a point or vector, a list of 2 numbers a 2D vector. |
| record | `{ key: value, ... }` with distinct keys in written order |
| function | a lambda (`x => ...`, `(a, b) => ...`) or a built-in |
| element | a face, edge or vertex, only inside a predicate |

## Names and `let`

`let a = 1, b = a * 2` defines constants, evaluated in order. A definition sees only the names
defined above it, which also means a function can't call itself. Names can't be redefined
(`redefined`), and built-in function names and `PI` can't be defined (`reserved`). An unknown
name is the error `unknown-name`. For `sin`, `cos`, `tan`, `asin`, `acos`, `atan`, `atan2`,
`radians` and `degrees` the error explains the degree-based alternative.

A lambda captures the scope it was written in. Its parameters may shadow outer names. Lookup goes
from the innermost lambda's parameters outward, then through the `let` names, then the built-in
functions, then `PI`, which is 3.141592653589793 (the binary64 nearest π).

## Operators

| operator | operands | result |
| --- | --- | --- |
| `+ - * /` | numbers | binary64 operation. Division by zero is `domain`. |
| `%` | numbers | `fmod(a, b)` ([numerics.md](numerics.md)): exact, with the sign of `a`. `b = 0` is `domain`. |
| `+ - * /` | numeric lists of equal length, or a list and a number | element-wise. A number is broadcast to every element. `number / list` is an error. |
| `+` | strings | concatenation |
| `-` (unary) | number or numeric list | negation (element-wise). `+` (unary) returns its operand. |
| `< <= > >=` | numbers | boolean. Other kinds are an error. |
| `== !=` | same kind | numbers by value, booleans, strings by content, lists element by element (same length). Comparing different kinds, records or functions is an error. |
| `and or` | booleans | short-circuit: the right side isn't evaluated when the left decides. A non-boolean operand is an error. |
| `not` | boolean | |
| `x[i]` | list, integral number | element `i`, counting from 0. Out of range is an error. |
| `x.name` | record | the field's value. A missing field is an error. |
| `x.x x.y x.z` | list of 2 or 3 numbers | the first, second, third element |
| `f(args)` | function | call. A lambda's parameter count must match. Calls nest at most 200 deep. |

Precedence from lowest to highest: lambda, `or`, `and`, `not`, comparisons, `+ -`, `* / %`,
unary `- +`, then call, index and member access.

## Built-in functions

Every function is defined in [numerics.md](numerics.md) (the `dm_` names). Trigonometry works in
degrees.

| function | result |
| --- | --- |
| `abs(x)` `sqrt(x)` `floor(x)` `ceil(x)` `round(x)` `trunc(x)` | `round` is half away from zero. `sqrt` of a negative number is `domain`. |
| `sign(x)` | −1, 0 or 1 |
| `min(a, b, ...)` `max(a, b, ...)` | over the arguments, or over a single list argument (which must not be empty). Ties: `min` keeps the earlier value. |
| `pow(x, y)` `exp(x)` `log(x)` | `log` of a number ≤ 0 is `domain` |
| `hypot(x, y)` | `dm_hypot(x, y)`. With three arguments, `sqrt(x*x + y*y + z*z)`. |
| `sind(d)` `cosd(d)` `tand(d)` | |
| `asind(x)` `acosd(x)` | degrees. `x` outside −1..1 is `domain`. |
| `atand(x)` `atan2d(y, x)` | degrees |
| `clamp(x, lo, hi)` | `lo` if `x < lo`, else `hi` if `x > hi`, else `x` |
| `lerp(a, b, t)` | `a + (b - a) * t`, for numbers or element-wise for numeric lists of equal length |
| `len(list)` | number of elements (also the byte length of a string) |
| `length(v)` | `sqrt` of the sum of squares, summed in order |
| `dot(a, b)` | sum of products, in order. The lists must have equal length. |
| `cross(a, b)` | 3-vectors: `[ay*bz - az*by, az*bx - ax*bz, ax*by - ay*bx]` |
| `normalize(v)` | `v / length(v)`. A zero vector is an error. |
| `dist(a, b)` | `length(a - b)` for 3-vectors |
| `range(n)` `range(a, b)` | the whole numbers `a, a + 1, …` below `b` (`a` defaults to 0): `range(3)` is `[0, 1, 2]`; empty when `b <= a`. Arguments that aren't whole numbers, or more than 65536 numbers, are an error. |
| `map(list, f)` | `[f(x0), f(x1), …]`, in order; with a function of two parameters, `f(x, i)` with i the index. `map(range(12), k => { duration: 0.08, offset: [0, 2 * k] })` is a frame list. |
| `concat(a, b, ...)` | one list of the items of the lists, in order. An argument that isn't a list, or more than 65536 items, is an error. |

| `srgb(x)` | the linear value of a screen (sRGB) value x in 0..1, as colors are given: `x / 12.92` if `x <= 0.04045`, else `pow((x + 0.055) / 1.055, 2.4)`. Element-wise for a numeric list: `srgb([0.6, 0.3, 0.2])`. |
| `rgb('#9b4a36')` | the linear color of an sRGB hex color: `srgb` of each pair of digits / 255, as a list of three. The `#` may be left out. |

## Predicates and element views

A predicate is a one-parameter function that an operation calls once per candidate element, in
ascending index order. It must return a boolean. Its parameter receives an **element**, whose
properties are computed from the mesh as it is at that step.

**Face** `f`:

| property | value |
| --- | --- |
| `f.center`, `f.x` `f.y` `f.z` | the mean of the corner positions: the sum in corner order, divided by the corner count, per component |
| `f.normal` | the Newell normal ([model.md](model.md)), normalized. A zero vector for a face without area. |
| `f.area` | half the length of the Newell vector |
| `f.sides` | number of corners |
| `f.material` | material name |
| `f.smooth` | shaded smooth |
| `f.has(tag)` | the face has the tag |
| `f.facing(dir[, tol])` | `dot(f.normal, d) >= cosd(tol)`, with `d` the unit direction (`'+x'`, ... or a vector, normalized) and `tol` defaulting to 5 degrees |

**Vertex** `v`:

| property | value |
| --- | --- |
| `v.co`, `v.x` `v.y` `v.z` | position |
| `v.valence` | number of edges at the vertex (face edges and loose edges) |
| `v.faces` | number of faces using it |
| `v.boundary` | some edge at the vertex has exactly one face |
| `v.has(tag)` | some face using the vertex has the tag |

**Edge** `e` (an edge joins two vertices. `a` is the one with the lower index):

| property | value |
| --- | --- |
| `e.mid`, `e.x` `e.y` `e.z` | midpoint `(a + b) * 0.5` |
| `e.a`, `e.b` | endpoint positions |
| `e.length` | `length(b - a)` |
| `e.dir` | `normalize(b - a)` |
| `e.axis` | `'x'`, `'y'` or `'z'` when `b - a` has exactly two zero components, else `''` |
| `e.faces` | number of faces using the edge |
| `e.boundary` | exactly one face |
| `e.angle` | with exactly two faces: `acosd(clamp(dot(n0, n1), -1, 1))` of their unit normals, taking the faces in ascending order. 0 otherwise. |
| `e.sharp`, `e.seam` | edge attributes |
| `e.has(tag)` | some face using the edge has the tag |

`uv.move`'s predicate isn't given an element but a corner's texel, a list of two numbers
([operations.md](operations.md)).

Asking for a property the element doesn't have is an error that lists the valid ones.

## Argument types

Each operation parameter has a type ([operations.md](operations.md)). An argument that doesn't
fit is the load error `type`, naming the parameter and the expected form.

| type | accepts |
| --- | --- |
| number | a number |
| whole number | an integral number within ±2147483647 |
| boolean, string | that kind |
| one of `'a' \| 'b'` | one of the listed strings |
| `[x, y, z]`, `[u, v]` | a list of 3 (or 2) numbers |
| number or vector | a number, or a list of 3 (or 2) numbers |
| direction | `'+x' '-x' 'x' '+y' '-y' 'y' '+z' '-z' 'z'` (unsigned means +), or a non-zero 3-vector. Vectors are normalized when used. |
| directions | a direction (taken as a list of one; three numbers are one vector) or a non-empty list of directions |
| axis | `'x'`, `'y'` or `'z'` |
| point or cursor | a 3-vector, or `'cursor'` |
| points | a 3-vector (taken as a list of one) or a non-empty list of 3-vectors |
| faces | a non-empty list of non-empty lists of 3-vectors |
| line | a list of at least 2 3-vectors |
| line or lines | a line, a list of at least 2 3-vectors (taken as a list of one), or a non-empty list of lines |
| outlines | a non-empty list of non-empty lists of 2-vectors |
| outline or outlines | an outline (taken as a list of one), or a non-empty list of outlines. An outline is a non-empty list of 2-vectors, or a rectangle `[x0, y0, x1, y1]`, which stands for `[[x0, y0], [x1, y0], [x1, y1], [x0, y1]]`: from its first corner, along x first |
| rectangle or rectangles | a list of 4 numbers (taken as a list of one), or a non-empty list of them |
| colors | a non-empty list whose items are each a number (a gray) or a list of 3 numbers |
| predicate | a function of one parameter |
| numbers | a number (taken as a list of one) or a non-empty list of numbers |
| strings | a string (taken as a list of one) or a list of strings |
| record | a record. Its fields are checked when the step runs. |
| whole number or vector | a whole number ≥ 1, or a list of 2 (or 3) whole numbers ≥ 1 |
| pivot | `'median' 'bounds' 'origin' 'individual' 'cursor'`, or a 3-vector |

Arguments bind in order. Positional arguments fill the positional parameters in order, then named
arguments fill parameters by name, positional ones included. An unknown name is `unknown-option`,
with a suggestion when one is close. A parameter given twice, or too many positional arguments,
is `arguments` (load time), or `syntax` when an option name is repeated. A missing required
parameter is `missing-option`.
