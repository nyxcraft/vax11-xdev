# vax11-cc — user guide

`vax11-cc` is the C compiler **driver** — the Berkeley `cc` (SCCS 4.21), the
program that runs the preprocessor, compiler, optimiser, assembler and linker in
order and hands each the right arguments. It compiles nothing itself. It is a
*cross* driver: it finds its passes relative to itself and targets the VAX, and
it runs on your host.

For why it is built the way it is — the pass discovery, the universe model — see
the [design document](design.md).

---

## 1. Synopsis

```
vax11-cc [-c] [-S] [-E] [-P] [-O] [-g] [-p[g]] [-w] [-J]
         [-Dname[=def]] [-Uname] [-Idir] [-Ldir] [-o outfile]
         [--universe=ERA | -u ERA] [--std=ERA] file ...
```

Each `file.c` is preprocessed, compiled, assembled, and (unless a stage flag
stops earlier) all objects are linked with crt0 and `-lc` into `a.out` or `-o`'s
target. `file.s` is assembled; `file.o` is passed to the linker.

---

## 2. Options

| option | meaning |
|---|---|
| `-c` | compile and assemble to `.o`; do not link |
| `-S` | stop after the compiler, leaving `.s` |
| `-E` | preprocess only, to standard output |
| `-P` | preprocess only, to `.i` (no `# line` lines) — obsolete, use `-E` |
| `-O` | run the `c2` peephole optimiser |
| `-g` / `-go` | debugging info (new / old format); disables `-O` |
| `-p` / `-pg` | profiling: link `mcrt0.o` / `gcrt0.o` and `-lc_p` |
| `-w` | suppress compiler warnings |
| `-J` | jumps not relaxed branches (4.3BSD-Quasijarus) |
| `-Dname[=def]`, `-Uname`, `-Idir`, `-C` | passed through to `cpp` |
| `-Ldir` | added to the linker's library search path |
| `-o outfile` | name the output |
| `-B<dir>` / `-t[012p]` | substitute some passes from `<dir>` (see §6) |
| `--universe=ERA` / `-u ERA` | the runtime era (see §4) |
| `--std=ERA` | the a.out object format (see §5) |

---

## 3. The pipeline and where the passes come from

`cpp → pcc → c2 → as → ld`, with the crt0 startup object and `-lc` on the link.
cc carries **no compiled-in paths**. It resolves its own real location through
`/proc/self/exe` — so the install's plain-name and `vax11-*` links both resolve
to the actual driver — and finds everything relative to that:

1. each **pass** — its environment variable (`VAX11_CPP`, `VAX11_CCOM`,
   `VAX11_C2`, `VAX11_AS`, `VAX11_LD`), else `VAX11_TOOLDIR`, else a sibling
   sharing the `vax11-` prefix;
2. the **crt0** — `VAX11_CRT0` (`VAX11_MCRT0`/`VAX11_GCRT0` for profiling), else
   `lib/crt0.o` beside it;
3. the **library and headers** — `-L<dir>/lib` (so `-lc` resolves the installed
   `libc.a`) and `-I<dir>/include` (the matched target headers), each added after
   your own `-L`/`-I` so yours are searched first.

So an installed `vax11-cc` compiles and links with nothing but a source file —
the passes, `libc.a`, `crt0.o` and the headers are all found beside it — and the
build or test harness can still override any of them through its variable.

---

## 4. `--universe=` / `-u` — the runtime era

The universe is the VAX UNIX era the program is *for*. Select it with
`--universe=ERA`/`-u ERA`, or by exporting `VAX11_UNIVERSE` (what the
`vax11-universe` command does); an explicit flag wins over the environment. cc
passes it down to every pass through the environment, so:

- **`ld`** stamps the era id into the image (`__univ`), which the one universal
  `vax11-libc` reads to dispatch, at run time, the calls whose ABI changed
  between releases — this is what makes the binary *behave* as that era — and
  writes the executable in that era's **native format** (its magic, data page
  and symbol-table shape), so the target's own kernel loads it and its own `nm`
  reads it: System III OMAGIC, V7/32V and 3BSD NMAGIC, 4.0BSD-onward ZMAGIC;
- **`cpp`** takes its source era from it (the "missing endif" check);
- **`apsim`**, when you run the result, uses it as the emulated-kernel ABI.

The **intermediate** objects (and the libc) stay one universal format so they
all link together; only the final executable is converted to the era's native
format — universal in, native out. Names are the canonical universes and their
historical aliases: `32v`, `sys3`, `3bsd`, `bsd42`, `bsd43`, `ultrix`, `net2`,
`netbsd`, `openbsd`, … (`vax11-universe --list` shows them all).

```
vax11-universe bsd43            # export VAX11_UNIVERSE=bsd43 for the shell
vax11-cc foo.c -o foo           # foo runs as 4.3BSD
vax11-cc --universe=32v foo.c -o foo   # or pick the era per compile
```

---

## 5. `--std=` — the object format

`--std=ERA` selects the **a.out object format** — magic, page rounding, symbol
table — that a period assembler produced, forwarded to `as` and `ld`. It is a
byte-exact **reproduction** control, separate from `--universe`: use it when you
need objects whose bytes match a particular era's, and supply era-matching crt0
and libc yourself. For an ordinary working build you do not need it; the default
(4bsd) format is what the universal libc links. See the design document for why
format and runtime era are kept apart.

---

## 6. Substituting passes: `-B` and `-t`

`-B<dir>` names a directory of alternative passes and `-t[012p]` selects which to
replace (`0` the compiler, `2` c2, `p` cpp; the default set is `012p`). Unlike
Berkeley's cc there is **no `/usr/new` default**: `-t` without `-B<dir>` is an
error rather than a guess at a path that is not there.

---

## 7. Exit status

Zero on success; non-zero if any pass fails (the driver stops the affected file
and reports). A `Fatal error in <pass>` means a pass died; `Can't find <pass>`
means discovery failed — set the pass's environment variable or check the
install layout.

---

## 8. Examples

```
vax11-cc -o hello hello.c             # compile+link; headers and libc found beside cc
vax11-cc -c foo.c                     # compile to foo.o
vax11-cc -O -S foo.c                  # optimised assembly, foo.s
vax11-cc -E -DDEBUG -I. foo.c         # preprocess only
vax11-cc --universe=bsd43 -o foo foo.c bar.o -lm   # link as 4.3BSD
vax11-cc -pg -o foo foo.c             # profiled build (gcrt0 + -lc_p)
```

Continue to the [design document](design.md) for pass discovery, the two-axis
universe model, and the link path.
