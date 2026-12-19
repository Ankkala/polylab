# Syntax

## Text

A file is a sequence of bytes, read as UTF-8. Outside strings and comments only ASCII characters
may appear. Line ends are `\n`, and a `\r` anywhere is ignored, so `\r\n` works. Spaces and tabs
separate tokens.

`#` starts a comment that runs to the end of the line.

## Tokens

| token | form | notes |
| --- | --- | --- |
| number | `digits [ "." digits ] [ ("e" \| "E") ["+" \| "-"] digits ]` | No sign, which is the unary operator. No leading or trailing bare `.`: `.5` and `5.` are errors. At most 15 significant digits, and the decimal exponent must stay within ±22 after normalization. The value is the correctly rounded binary64 ([numerics.md](numerics.md) §5). A letter right after a number is an error. |
| string | `'...'` or `"..."` | Ends on the same line at the same quote character. There are no escapes, so a string can't contain its own quote character. |
| name | `[A-Za-z_][A-Za-z0-9_]*` | |
| punctuation | `( ) [ ] { } , : . + - * / % < > <= >= == != = =>` | `!` alone, `&` and `\|` are errors that suggest `not`, `and` and `or`. |

`and`, `or` and `not` are operator keywords, except when the next character after optional
spaces is `:`. Then they are names, as in `select.faces ..., and: true`. `true` and `false` are
boolean literals. `let` starts a definition.

## Statements and lines

A statement ends at the end of its line, with two exceptions where the line continues:

- inside `( )`, `[ ]` or `{ }`;
- after a token that can't end a statement: `,` `(` `[` `{` `=>` `=` `:` `.` `+` `-` `*` `/`
  `%` `<` `<=` `>` `>=` `==` `!=` `and` `or` `not`.

Blank lines and comment-only lines are ignored.

## Grammar

```ebnf
file        = { blank } version { statement } ;
version     = "plob3d" number NEWLINE ;                 (* number's text is the version, e.g. 0.1 *)
statement   = ( let | param | operation ) NEWLINE ;
param       = "param" name "=" expr [ "," arguments ] ;
let         = "let" binding { "," binding } ;
binding     = name "=" expr ;
operation   = opname [ arguments ] ;
opname      = name { "." name } ;                       (* one of the operations in operations.md *)
arguments   = argument { "," argument } [ "," ] ;
argument    = [ name ":" ] expr ;                       (* positional arguments come first *)

expr        = lambda | or ;
lambda      = ( name | "(" [ name { "," name } ] ")" ) "=>" expr ;
or          = and { "or" and } ;
and         = not { "and" not } ;
not         = "not" not | comparison ;
comparison  = sum [ ( "<" | "<=" | ">" | ">=" | "==" | "!=" ) sum ] ;   (* no chaining *)
sum         = product { ( "+" | "-" ) product } ;
product     = unary { ( "*" | "/" | "%" ) unary } ;
unary       = ( "-" | "+" ) unary | postfix ;
postfix     = primary { "(" [ arguments ] ")" | "[" expr "]" | "." name } ;   (* named arguments: material nodes only *)
primary     = number | string | "true" | "false" | name
            | "(" expr ")" | "[" [ items ] "]" | "{" [ fields ] "}" ;
items       = expr { "," expr } [ "," ] ;
fields      = name ":" expr { "," name ":" expr } [ "," ] ;
```

Binary operators are left-associative. A lambda's body extends as far as possible, so in
`f => f.z > 0 and f.x < 1` the whole comparison is the body. A comma ends it, which is why
`where: f => f.z > 0, expect: 4` reads as intended.

Limits: 256 items in a list or call, 64 fields in a record, 16 lambda parameters, 64 arguments
in an operation.

## The version line

The first statement, after any blank or comment lines, must be `plob3d` followed by the version
number. Its source text is compared exactly with the versions the engine implements: `0.1` and
`0.10` are different versions. A missing or unknown version is the error `version`.

A model can declare params: `param name = value, range: [lo, hi]` (model.md), a statement like
`let` whose value a referencing file may replace.

A material file starts with `plobmat` and its own version instead, and has the statements of
[materials.md](materials.md) (`graph`, `param`, `let`, `output`) in place of operations.

## Words left out on purpose

These words are errors (`syntax`) with an explanation, because the format deliberately has no
control flow:

| word | message |
| --- | --- |
| `for`, `while`, `repeat` | no loops: model one part, then copy it (duplicate, mirror, array) |
| `if`, `else` | no conditionals: each step runs once |
| `def`, `function`, `return` | no procedures: helpers are one-expression `let` functions that compute values |
| `const`, `var` | use `let` |
| `import`, `include` | no textual inclusion: files name other files only through path arguments ([files.md](files.md)) |

## Errors

Syntax errors are reported with code `syntax` at the offending token's line and column. After an
error the parser skips to the end of the statement and continues, so one load reports every
syntax error in the file. A file with any load-time error doesn't run.
