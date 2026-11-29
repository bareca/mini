<h1 align="center">Mini</h1>

<p align="center">
  <em>A tiny, statically typed, indentation-based language with <strong>7 keywords</strong>,
  no loops and a garbage collector. It compiles to native code through LLVM.</em>
</p>

<p align="center">
  <a href="https://github.com/bareca/mini/actions/workflows/ci.yml"><img src="https://github.com/bareca/mini/actions/workflows/ci.yml/badge.svg" alt="CI"></a>
  <img src="https://img.shields.io/badge/written%20in-C-blue" alt="written in C">
  <img src="https://img.shields.io/badge/backend-LLVM%20IR-orange" alt="LLVM IR backend">
  <img src="https://img.shields.io/badge/keywords-7-brightgreen" alt="7 keywords">
  <img src="https://img.shields.io/badge/license-MIT-lightgrey" alt="MIT license">
</p>

```python
fact(n: int): int
    if n <= 1
        return 1
    return n * fact(n - 1)

main(): nil
    print("10! =", fact(10))      /* 10! = 3628800 */
```

## Highlights

- **Seven keywords:** `and or not if elif else return`. Nothing else is reserved syntax.
- **Static types, always explicit:** `int float string bool nil`; only tables may omit the annotation.
- **No loops.** Recursion does the work, and tail calls compile to jumps: 100 million iterations run in constant stack.
- **Tables** (Lua-style) are the one data structure: lists, dictionaries, trees and graphs.
- **Automatic garbage collection** (Boehm GC) and a 1 GiB stack for deep recursion.
- **A complete compiler written from scratch in C:** flex lexer with indentation handling, bison grammar (zero conflicts), semantic analysis with type annotation, LLVM IR code generation.
- **Readable diagnostics** with line and column, for lexical, syntax, semantic and run-time errors.

## How it works

```mermaid
flowchart LR
    A["prog.mini"] --> B["Lexer<br/>flex + INDENT/DEDENT"]
    B --> C["Parser<br/>bison"]
    C --> D["AST"]
    D --> E["Semantic analysis<br/>symbols + types"]
    E --> F["Code generator<br/>LLVM IR"]
    F --> G["clang / opt + llc"]
    R["runtime (rt.c)<br/>tables, strings, GC"] --> G
    G --> H["native executable"]
```

Try the programs in [`examples/`](examples/) (recursion, lists, strings, generics, trees, graph search, quicksort, flattening nested tables).

## Install (any PC) and use it like `python3 file.py`

Works on Linux and on Windows through **WSL** (Ubuntu/Debian). Do not copy compiled files between
machines: build on each machine.

```sh
# 1. tools (once per machine)
sudo apt update
sudo apt install build-essential flex bison clang libgc-dev

# 2. get the sources, build, install the `mini` command into ~/.local/bin (no sudo)
unzip mini-compiler.zip && cd mini
make
make test          # optional: 64 tests
make install       # or: make install BIN_NAME=glmini   (choose the command name)
                   # or: sudo make install PREFIX=/usr/local   (all users)

# 3. make sure ~/.local/bin is on PATH (skip if `mini --help` already works)
echo 'export PATH="$HOME/.local/bin:$PATH"' >> ~/.bashrc && source ~/.bashrc
```

After that, from any folder:

```sh
mini prog.mini [args]              # build + run, like python3 prog.py
mini build prog.mini -o prog       # standalone executable (-O0..-O3, default -O2)
mini ll prog.mini                  # print the LLVM IR
```

A script can also be executable: put `#!/usr/bin/env mini` on line 1, `chmod +x prog.mini`, run `./prog.mini`.
`make uninstall` removes everything. Other distros: Fedora `sudo dnf install gcc make flex bison clang gc-devel`,
Arch `sudo pacman -S base-devel flex bison clang gc`. (macOS is untested; its stock bison is too old, install bison from Homebrew.)
If you unzipped on Windows and get `bad interpreter` / `^M` errors: `sed -i 's/\r$//' mini tests/run_tests.sh`.

**Editor (VS Code):** [`editors/vscode`](editors/vscode) is a small extension with syntax highlighting, bracket
matching, auto-indent and 4-space indentation for `.mini` files (Mini rejects tabs).

```sh
cd editors/vscode && npx @vscode/vsce package      # builds mini-lang-0.1.0.vsix
code --install-extension mini-lang-0.1.0.vsix      # then reload VS Code
```
Without the extension, use *Ctrl+Shift+P → Convert Indentation to Spaces* when you hit the tab error.

## Build, test, run from the source folder

```sh
make                      # builds ./minic and build/rt.o
./mini run   prog.mini    # compile + run (without installing)
make test                 # 64 tests (programs, run-time errors, diagnostics, snapshots)
```

The compiler itself (same options as your deiGo compiler):

| command | does |
|---|---|
| `./minic < p.mini > p.ll` | emit LLVM IR (only if there are no errors) |
| `./minic -l < p.mini` | tokens (incl. `NEWLINE`/`INDENT`/`DEDENT`) + lexical errors |
| `./minic -t < p.mini` | abstract syntax tree |
| `./minic -s < p.mini` | symbol tables + AST annotated with types |
| `--typed-ptr` / `--opaque-ptr` | LLVM pointer syntax: typed (`i8*`, LLVM ≤ 16, e.g. v7) or opaque (`ptr`, LLVM ≥ 15). `./mini` picks it from the installed LLVM (≥ 17 ⇒ opaque). |

Diagnostics go to **stderr** (`Line L, column C: message`), IR goes to stdout; exit status 1 on any error.
Manual pipeline: `./minic < p.mini > p.ll && clang -O2 p.ll build/rt.o -lgc -lm -o p`.
If you use bare `llc`, run `opt -O2` first — tail-call elimination happens in the IR optimiser, not in `llc`.

## The language

**Seven keywords:** `and or not if elif else return`.
`int float string bool nil table any true false print input len keys type format ord chr` are *predeclared
identifiers* (they cannot be redefined, but they are not keywords).

**Types:** `int` (64-bit), `float` (double), `string` (immutable, UTF-8 bytes), `nil`, `bool`, and `table`.
Annotations are mandatory for the five scalar types and may be left out only for tables.
`any` is an explicit "any value" type for generic helpers (see below).

### Strings

```python
name: string = "Dinis"
age: int = 21
print(f"My name is {name}, next year {age + 1}")        /* f-strings, like Python */
print(f"pi ~ {3.14159:.2f} [{age:>5}] [{age:05d}] [{255:#x}] [{1234567:,}] [{0.256:.1%}]")
print(f"{{literal braces}} and {name.upper()} and {t["key"]}")
print(name[1:3], name[:2], name[-2:], name[:])           /* slices; negative and out-of-range bounds like Python */
```

* **f-strings:** `f"... {expr} ..."`. The expression can be anything (calls, methods, indexing, even string literals).
  `{{` and `}}` give literal braces. A `:spec` after the expression is a Python-style format spec:
  `[[fill]align][sign][#][0][width][,|_][.precision][type]` with align `< > ^`, types `d f F e E g G % x X o b s`.
  The lexer rewrites `f"a{x}b"` into `("a" + string(x) + "b")` and `{x:spec}` into `format(x, "spec")`.
* **Slicing:** `s[a:b]`, `s[a:]`, `s[:b]`, `s[:]`. Negative bounds count from the end, out-of-range bounds are clamped.
  `s[-1]` is the last byte. Slices also work on tables (see below); on an `any` value they pick string or table at run time.
* **Methods:** `s.upper()` `s.lower()` `s.strip()` `s.find(sub)` (-1 if missing) `s.contains(sub)` `s.startswith(p)`
  `s.endswith(p)` `s.replace(old, new)` `s.split(sep)` → table · `sep.join(table)` · `s.repeat(n)`.
  Calling a method on an `any` value checks at run time that it is a string.
* **Functions:** `len(s)`, `ord(c)` / `chr(n)` (Unicode code points), `format(value, spec)`, `string(x)`.
* Strings are UTF-8 *bytes*: `len("é")` is 2 and slices/indexes cut by byte (like C), while `ord`/`chr` use whole code points.

```
/* comments: C style, can span lines or sit on one line */
limit: int = 10                      /* global variable (typed)            */
names = {"a", "b"}                   /* global table (annotation optional) */

area(w: float, h: float): float      /* params and result are typed        */
    return w * h

describe(t): string                  /* no annotation => table             */
    return "size " + string(len(t))

main(): nil                          /* nil = returns nothing              */
    x: int = 3                       /* declare                            */
    x = x + 1                        /* assign                             */
    t = {1, 2, name = "n", [10] = "ten"}   /* first assignment of a table declares it */
    t.name = "m"                     /* same as t["name"]                  */
    t[len(t)] = 99                   /* append                             */
    if x > 3 and not (x == 5)
        print("big", t)
    elif x == 0
        print("zero")
    else
        print("small")
```

* **Layout:** blocks are indented (spaces only; tabs in indentation are an error). Newlines inside `() [] {}` are ignored. No `:` after `if`/`else`; the colon only introduces a type.
* **Control flow:** only `if / elif / else` and `return`. There are no loops — use recursion.
* **Operators:** `or`, `and`, `not` (bool only, short-circuit) · `== != < <= > >=` · `+ - * / %` · unary `-` · `[]` and `.`
* **Builtins:** `print(a, b, ...)` (space separated, newline at the end) · `input()` / `input(prompt)` → string ("" at EOF) · `len(string|table)` · `keys(table)` · casts `int(x) float(x) string(x)` · `type(x)` → `"int" "float" "string" "bool" "nil" "table"`.

### Tables

A table is a hash map with insertion order: lists, dictionaries, trees and graphs are all tables.
`{1, 2, 3}` uses keys `0, 1, 2`; `{name = "x"}` uses string keys; `{[expr] = v}` any key.
`t[k] = nil` deletes. Missing keys read as `nil`. Float keys with an integral value equal the int key.
Table references are **nullable** (`node.left == nil`); indexing a nil raises a run-time error.

#### Lists: slices and methods

The **list part** of a table is the run of integer keys `0, 1, 2, ...` up to the first gap. Slices and the methods
below work on it (so `{1, 2, k = "v"}[:]` is `{1, 2}`); `copy()` and `contains()` look at every entry.

```python
t = {5, 3, 8, 1}
print(t[1:], t[:2], t[-2:], t[1:3])           /* {3, 8, 1} {5, 3} {8, 1} {3, 8}: a new table, like Python */
print(t.copy().sort(), t.copy().sort().reverse())   /* {1, 3, 5, 8} {8, 5, 3, 1} */
t.append(9).append(7)                          /* mutating methods return the table, so they chain */
print(t.pop(), t.pop(0), t.pop(-2), t)         /* 7 5 1 {3, 8, 9} */
```

| method | does |
|---|---|
| `t.append(v)` · `t.insert(i, v)` · `t.extend(other)` | add elements (return `t`); `insert` clamps and accepts negative `i` |
| `t.pop()` · `t.pop(i)` | remove and return an element (`pop()` is the last one; `i` may be negative) |
| `t.remove(v)` | remove the first element equal to `v` (error if absent), returns `t` |
| `t.index(v)` · `t.contains(v)` | position of `v` (-1 if absent) · is `v` stored under any key? |
| `t.sort()` · `t.reverse()` | in place, stable; `sort` needs all numbers or all strings (return `t`; use `t.copy()` to keep the original) |
| `t.copy()` | shallow copy of every entry |

`append(nil)`/`insert(i, nil)` are errors (tables cannot store `nil`). Methods on a `nil` table raise a run-time error.
The name `contains` exists for strings and tables, so on an `any` receiver write the receiver's type first
(`s: string = x`), the other method names are unambiguous.

Table elements have type `any`. An `any` value is converted, with a run-time check, wherever a type is
required (`x: int = t[0]`, function arguments, `return`, `if` conditions, or an operator whose other operand has a
concrete type). `any op any` is a compile error — cast one side: `int(t[0]) + int(t[1])`. `==`/`!=` with `any` compare dynamically.

### `any`: generic helpers

You can also write `any` yourself, for variables, parameters and return types. Any value can be stored in an `any`
(it is boxed), and `type(x)` tells you what is inside:

```python
push(t, v: any)                      /* works for ints, strings, tables, nil ... */
    t[len(t)] = v
    return t

describe(v: any): string
    return f"{type(v)}: {v}"

main(): nil
    xs = push(push({}, 1), "two")
    print(describe(xs[1]))           /* string: two */
    n: int = xs[0]                   /* checked when it flows back into a typed context */
```

### Conversions
`int → float` happens implicitly; everything else needs `int()`, `float()` or `string()`.
`/` on two ints is integer division (truncates toward zero); `%` follows C.

## Design decisions to review (your spec left these open)

1. **Predeclared identifiers instead of keywords** — keeps the keyword count at exactly 7.
2. **No annotation ⇒ `table`** (variables, parameters, return types). So a procedure must say `: nil`.
   Generic helpers use an explicit `any` annotation instead (the escape hatch is opt-in, so scalars stay explicit).
3. **Conditions must be `bool`** (no Lua/Python truthiness) — consistent with static typing.
4. **`int` is 64-bit**, not Python's arbitrary precision.
5. **Table keys start at 0** (Python-like). Change the `pos` counter in `gen_expr`/`N_TABLE` for 1-based.
6. **Scoping is per block**; a function's parameters and top-level locals share one scope.
7. **Beyond `print`/`input`:** `len`, `keys`, `int`, `float`, `string`, `type`, `format`, `ord`, `chr`, plus string *methods*
   (so names like `find`, `split` or `join` are not reserved: only the builtin functions above are).
8. The parser **stops at the first syntax error** (error recovery is unreliable with INDENT/DEDENT); lexical errors after it are still reported.

## How recursion is made practical
* LLVM turns tail calls (`return f(...)`) into jumps at `-O1` and above: 100 million iterations run in constant stack.
* Non-tail recursion gets a **1 GiB stack** (`rt_init` raises the limit and re-executes once); infinite recursion ends with a clear message instead of a bare segfault.
* **Garbage collection:** Boehm GC (`-lgc`). Peak memory of the 2-million-table stress test: 10 MB with the collector, 1.1 GB without. If `libgc` is missing the runtime still builds, but never frees.

## Source map

| phase | file |
|---|---|
| 1. lexical analysis | `src/mini.l` — scanner + layout filter producing `NEWLINE/INDENT/DEDENT` |
| 2. syntax analysis | `src/mini.y` (grammar, zero conflicts), `src/ast.c/.h` (AST, printer, free) |
| 3. semantic analysis | `src/semantic.c/.h` — symbol tables, type checking, annotation, sorted diagnostics |
| 4. code generation | `src/codegen.c/.h` — LLVM IR; `runtime/rt.c` — boxes, tables, strings, I/O, GC |
| driver | `src/main.c`, `mini` (shell script), `Makefile`, `tests/` |

Value representation in IR: `int→i64`, `float→double`, `bool→i1`, `nil→i64 0`, `string/table/any→i8*`.
All locals are `alloca`s in the entry block, so LLVM can promote them to registers.

## Ideas / roadmap

- More table helpers (`values()`, `min`/`max`/`sum`) and slice steps (`s[::2]`)
- Syntax-error recovery instead of stopping at the first error

## License

MIT, see [LICENSE](LICENSE).
