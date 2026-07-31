# vax11-cpp — user guide

`vax11-cpp` is the C preprocessor the VAX pcc was built against — John Reiser's
`cpp` (1978), the pre-ANSI one. It handles `#include`, `#define`, macro
expansion, and the `#if` family, and it is a **cross** preprocessor: it looks for
headers in the target tree, not the host's `/usr/include`. It runs on your host.

For why it is pre-ANSI on purpose, and how each release's behaviour is selected,
see the [design document](design.md).

---

## 1. Synopsis

```
vax11-cpp [-C] [-P] [-R] [-M] [-Dname[=def]] ... [-Uname] ... [-Idir] ...
          [-nostdinc] [--std=RELEASE] [infile [outfile]]
```

With two filenames the first is the input and the second the **output** file;
with one, the input, output to stdout; with none, stdin to stdout.

---

## 2. Options

| option | meaning |
|---|---|
| `-Dname` / `-Dname=def` | define `name` as `1`, or as `def` |
| `-Uname` | undefine `name` (including a predefined one) |
| `-Idir` | add `dir` to the header search path (before the default) |
| `-nostdinc` | drop the default target include directory |
| `-C` | keep comments in the output |
| `-P` | no `# line` directives |
| `-R` | allow recursive macros |
| `-M` | (macro-dependency listing, as the original) |
| `--std=RELEASE` | which release's cpp to behave as (see §5) |

---

## 3. What is predefined

`vax11-cpp` predefines **`unix`** and **`vax`** (both to `1`), and the standard
**`__LINE__`** and **`__FILE__`**. That is the classic set — the machine and the
system — and everything else (`BSD`, `BSD4_2`, and so on) comes from the target
headers or from `-D`, exactly as it did historically; the compiler driver does
not add more.

---

## 4. It is a cross preprocessor

The header search path defaults to the **target** tree (set at build time by
`VAX11_INCLUDE`), not the host's `/usr/include`. Preprocessing VAX source against
the build machine's headers would silently pick up the wrong word sizes, struct
layouts, and feature macros — the output is still C, just C for another machine.
`-I` adds to the path as always, and `-nostdinc` drops the default.

---

## 5. `--std=` — which release this is

The one behaviour that changed across the releases is whether an **unterminated
conditional** at end of input is an error. The "missing endif" check first
shipped in **4.2BSD**; the releases before it (V7, 32V, 3BSD, 4.0, 4.1) and the
AT&T lineages that never merged it (System III, System V, Research V8–V10) have
none. So:

- **default** — the check is **on** (it is a real improvement);
- **`--std=<pre-4.2 or AT&T universe>`** — e.g. `sys3`, `3bsd`, `bsd41`, `svr2`,
  `v10` — turns it **off**, for source that predates the check;
- **`--std=<4.2BSD or later>`** — e.g. `bsd42`, `bsd43`, `net2`, `netbsd` — keeps
  it on.

An unknown `--std=` is refused, so a typo cannot quietly change what a file means.

The same era can be named as a **universe**: `--universe=ERA`/`-u ERA`, or the
`VAX11_UNIVERSE` the `vax11-universe` command exports (and `vax11-cc` passes
down). cpp has no object format, so for it the universe and `--std` select the
one same thing — the check — and an explicit `--std` still wins over the
environment. This is how a configured universe reaches cpp without a flag:

```
vax11-universe sys3        # export VAX11_UNIVERSE=sys3
vax11-cpp l3.c             # cpp now behaves as System III's, no --std needed
```

---

## 6. Exit status

- **0** — success.
- **non-zero** — a preprocessing error (a missing header, an unterminated
  conditional under a release that checks, a bad option).

---

## 7. Examples

```
vax11-cpp foo.c foo.i                 # preprocess to a file
vax11-cpp -DDEBUG -I. foo.c           # define a macro, add a search dir
vax11-cpp --std=sys3 l3.c             # a System III source with an open #ifdef
vax11-cpp -C -P foo.c                 # keep comments, drop line directives
```

Continue to the [design document](design.md) for the pre-ANSI contract, the
parser's provenance, and the character-table detail.
