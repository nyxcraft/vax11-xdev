# vax11-pcc — user guide

`vax11-pcc` is the VAX Portable C Compiler's pass 1: it reads (preprocessed) C
and writes VAX assembly. It is the middle of the classic pipeline, between the
preprocessor and the assembler. For how it works and why it is K&R, see the
[design document](design.md).

---

## 1. Synopsis

```
vax11-pcc [-X<flags>] [infile [outfile]]
```

With no file arguments it reads C from **stdin** and writes assembly to
**stdout** — which is how a compiler driver pipes it. A first non-flag argument
names the input file, a second names the output.

```sh
vax11-pcc < prog.i > prog.s          # stdin -> stdout
vax11-pcc prog.i prog.s              # or by name
```

The input is expected to be **already preprocessed** (pcc does not run `#include`
or macros itself); run `vax11-cpp` first.

---

## 2. The pipeline

pcc is one stage of the compile:

```sh
vax11-cpp prog.c | vax11-pcc | vax11-as -o prog.o        # then vax11-ld
```

- **`vax11-cpp`** — the preprocessor; also where a universe's era `#ifdef`s are
  decided.
- **`vax11-pcc`** — this tool: C → VAX assembly.
- **`vax11-as`** — the assembler; the object it writes is universal.
- **`vax11-ld`** — the linker; `--universe=ERA` converts the executable to that
  era's native format and stamps `__univ`.

`vax11-cc` is the driver that runs the four in order; use it for ordinary
compiles and reach for `vax11-pcc` directly to inspect the assembly a translation
unit produces.

---

## 3. The dialect

The source must be **K&R C**. Specifically:

- function definitions use the old parameter style —
  `f(a, b) int a; char *b; { … }` — not ANSI prototypes, which are a **syntax
  error**;
- implicit `int` (a function or declaration with no type) is accepted, with a
  warning;
- the pointer/int conversions are loose, again with warnings.

This is intentional and permanent (see the [design](design.md)): it is the
dialect the 32V-through-4.3BSD userland is written in. `long long` is **rejected
with a diagnostic** rather than silently truncated to `long`.

pcc emits no era-specific code — the same object serves every universe — so there
is no universe option here; select the era at link time with
`vax11-ld --universe=ERA` (or the `VAX11_UNIVERSE` that `vax11-universe` exports).

---

## 4. Options

pcc takes the classic `ccom` debug flags, all under `-X`:

| flag | meaning |
|---|---|
| `-Xr` | print the compiler release string |
| `-Xd` | dump declarations / symbol handling |
| `-Xi` | trace the initializer code |
| `-Xb` | trace the grammar/parse |
| `-Xt` | trace type handling |
| `-Xe` | dump expression trees |
| `-Xx` | extra expression-tree detail |
| `-Xg` / `-XG` | debug info (`-XG` selects the old style) |
| `-Xa` | trace allocation |
| `-XP` | profiling (`mcount` entry) |

These are internal tracing knobs for working on the compiler; ordinary compiles
need none of them.

---

## 5. Exit status

Zero when the translation unit compiled. Non-zero on a source error (with a
diagnostic naming the line and the identifier). A non-zero **signal** exit is a
compiler bug, not a source error — the suite treats a crash as categorically
worse than a rejection, because in this port every crash was a host-portability
bug rather than a limitation.

---

## 6. Examples

```sh
# see the assembly for one function
echo 'sq(x) int x; { return x*x; }' | vax11-pcc

# a full manual compile of a preprocessed unit
vax11-cpp -Dvax prog.c > prog.i
vax11-pcc < prog.i > prog.s
vax11-as -o prog.o prog.s

# pick the runtime era at link time; the object above is unchanged
vax11-ld --universe=bsd43 -o prog crt0.o prog.o -lc
```
