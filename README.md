<p align="center">
  <img src="assets/logo.svg" width="120" alt="Mini logo: four indented lines of code">
</p>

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
- **Batteries, but only a few:** f-strings, string and list methods, `open()` for files (`r`/`w`/`a`), `print(end=, sep=)`, and tiny `random` and `time` modules.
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
make test          # optional: 98 tests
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
cd editors/vscode && npx @vscode/vsce package      # builds mini-lang-0.3.0.vsix
code --install-extension mini-lang-0.3.0.vsix      # then reload VS Code
```
Without the extension, use *Ctrl+Shift+P → Convert Indentation to Spaces* when you hit the tab error.

**File icon (see your logo on every `.mini` file):**

```sh
./editors/file-icons/install-linux.sh        # Linux (Nemo, Nautilus, Thunar, Dolphin...), per user, no sudo
                                             # then restart the file manager:  nemo -q
```
```powershell
powershell -ExecutionPolicy Bypass -File editors/file-icons/install-windows.ps1   # Windows Explorer, current user
# from WSL: powershell.exe -ExecutionPolicy Bypass -File "$(wslpath -w editors/file-icons/install-windows.ps1)"
```
Both can be undone (`--uninstall` / `-Uninstall`). The VS Code extension also contributes the icon to the VS Code
explorer; icon themes that define their own `.mini` icon win. The artwork lives in [`assets/`](assets/)
(`logo.svg`, `mini-file.svg`, PNGs, `.ico` files and a 1280x640 `social-preview.png` for the GitHub repository card).

## Build, test, run from the source folder

```sh
make                      # builds ./minic and build/rt.o
./mini run   prog.mini    # compile + run (without installing)
make test                 # 98 tests (programs, run-time errors, diagnostics, snapshots)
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
`int float string bool nil table any file true false print input len type format open random time` are *predeclared
identifiers*: they cannot be redefined, but they are not keywords. The library helpers `keys values min max sum ord chr`
can be redefined: write your own `sum(...)` or a variable called `max` and yours wins.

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
* **Slicing:** `s[a:b]`, `s[a:]`, `s[:b]`, `s[:]`, and with a step `s[a:b:step]`, `s[::2]`, `s[::-1]`. Negative bounds count from the end,
  out-of-range bounds are clamped, a negative step walks backwards (all of it identical to Python's rules, checked exhaustively).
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
* **Builtins:** `print(a, b, ..., sep=" ", end="\n")` · `input()` / `input(prompt)` → string ("" at EOF) · `len(string|table)` · `keys(table)` · casts `int(x) float(x) string(x)` · `type(x)` → `"int" "float" "string" "bool" "nil" "table" "file"` · `open(path, mode)` (see below).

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

And four helper *functions* (library names, so you can still define your own with the same name):

| function | does |
|---|---|
| `values(t)` | the values of a table, in insertion order, as a list (the counterpart of `keys(t)`) |
| `sum(t)` | sum of the list part: an `int` if all are ints, a `float` otherwise (empty: `0`) |
| `min(t)` · `max(t)` | smallest / largest element of the list part (all numbers or all strings; an empty table is an error) |
| `min(a, b, ...)` · `max(a, b, ...)` | two or more numbers (int/float mix gives a float) or strings, no table needed |

`sum`, `min(t)` and `max(t)` return `any` (they read from a table), so `total: int = sum(xs)` checks at run time that the
result really is an int. Slices work with steps on tables too: `t[::2]`, `t[::-1]`.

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

### Output, files and the standard modules

```python
print("loading", end="")                       /* no newline: end= and sep= work like Python's */
print("a", "b", "c", sep=", ", end="!\n")       /* a, b, c! */

f: file = open("notes.txt", "w")               /* modes: "r" read (default), "w" write, "a" append */
f.write("first line\n")                        /* returns the number of bytes written */
f.write(f"{1 + 1} lines\n")
f.close()                                      /* close() flushes; closing twice is fine */

r: file = open("notes.txt")
print(r.readline(), end="")                    /* one line including its "\n"; "" at end of file */
print(r.read())                                /* everything that is left */
r.close()

missing: file = open("no/such/file.txt")       /* open() returns nil when it fails, it does not stop the program */
print(missing == nil)                          /* true */

random.seed(42)                                /* same seed => same numbers on every machine */
print(random.randint(1, 6), random.random())   /* inclusive range; float in [0, 1) */
deck = {"A", "K", "Q", "J"}
print(random.choice(deck), random.choices(deck, k=3), random.shuffle(deck.copy()))

t = time.now()                                 /* {year, month, day, hour, minute, second, weekday, yearday} */
print(f"{t.year}-{t.month:02d}-{t.day:02d}", time.strftime("%H:%M:%S"))
start: float = time.monotonic()
time.sleep(0.25)
print(time.monotonic() - start)                /* about 0.25 */
```

* **Files** (`file` is a type, so you can write `f: file`, take `file` parameters and compare with `nil`):
  `f.read()` · `f.readline()` · `f.readlines()` (a table of lines) · `f.write(s)` · `f.close()`.
  Reading a write-only file, writing a read-only one, or using a closed or `nil` file stops with a clear run-time error.
  Close files you write before reading them back; files still open when the program ends are flushed by the system.
* **`random`:** `seed(n)` · `random()` · `randint(a, b)` · `choice(t)` · `choices(t, k=1)` (with replacement) · `shuffle(t)`
  (in place, returns `t`). The generator is xoshiro256**, so the numbers are portable but are *not* the same as Python's.
* **`time`:** `time()` (epoch seconds) · `monotonic()` · `sleep(seconds)` · `now()` / `now(timestamp)` (a table, weekday 0 = Monday) ·
  `strftime(format)` / `strftime(format, timestamp)` (C `strftime` codes, local time; set `TZ` to change the zone).
* `random` and `time` are modules, not values: `x = random` is an error.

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
8. **`file` is the one handle type.** Files need a resource type, so `file` joins `table` as a nullable reference; `open()` returns `nil`
   on failure (like Lua) instead of raising an exception, and keyword arguments exist only for `print` (`end`, `sep`) and `random.choices` (`k`).
9. **Syntax errors are recovered from**, so one run reports every independent mistake (up to 25). See "Diagnostics" below.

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
| 4. code generation | `src/codegen.c/.h` — LLVM IR; `runtime/rt.c` — boxes, tables, strings, files, random, time, GC |
| driver | `src/main.c`, `mini` (shell script), `Makefile`, `tests/` |

Value representation in IR: `int→i64`, `float→double`, `bool→i1`, `nil→i64 0`, `string/table/any→i8*`.
All locals are `alloca`s in the entry block, so LLVM can promote them to registers.

## Diagnostics

Errors print as `Line L, column C: message` on stderr (exit status 1). Lexical, syntax and semantic errors are all reported
in one run. After a syntax error the parser resynchronises at the next statement, so you see every independent mistake:

```
Line 2, column 17: syntax error, unexpected end of line          x: int = a +
Line 3, column 18: syntax error, unexpected '*'                  y: int = b * * 2
Line 5, column 9: syntax error, unexpected indent                if a ==   (its whole body is skipped)
Line 15, column 5: syntax error, unexpected identifier, expecting ')'     print(n   <- never closed
```

How it works (the interesting part is that blocks are made of INDENT/DEDENT tokens, which must stay balanced):
the grammar has `error NEWLINE` rules for statements and top-level items, and the lexer's layout filter skips tokens up to a
safe point while counting INDENT/DEDENT. A broken `if`/function header skips its whole body (and the `elif`/`else` that
belonged to it); an unclosed `(`, `[` or `{` is detected when a line starts at the enclosing block's indentation, so it does
not swallow the rest of the file. A watchdog guarantees termination and reporting stops after 25 errors. On single-character
corruptions of valid programs this yields exactly one error 98% of the time, and a fuzzer (20,000 corrupted programs under
AddressSanitizer) found no crash, leak or hang.

## Ideas

Deliberately **not** planned, to stay minimal: loops, classes, exceptions, imports. Possible small future steps: first-class
functions (to allow `sort` with a key), checking the bodies of broken headers during recovery, and a code formatter.

## License

MIT, see [LICENSE](LICENSE).
