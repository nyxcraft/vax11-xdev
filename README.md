# vax11-xdev

A host-side, **multi-universe VAX-11 cross-development toolchain**. On a modern
LP64 Linux host it builds VAX programs — preprocess, compile, optimize, assemble,
link — into real VAX objects and executables, and runs them, unmodified, under a
user-mode VAX UNIX simulator. And it does both **faithfully across every VAX UNIX
era**: System III and V, 32V, 3BSD, 4.0–4.4 BSD (Tahoe, Reno, Net/1, Net/2), the
Research Eighth–Tenth Editions, Ultrix, and NetBSD/OpenBSD — from **one** set of
tools and **one** C library. No host floating point is used; VAX F/D/G/H
arithmetic is bit-exact softfloat.

```sh
make                                   # build every tool into ./bin
bin/vax11-cc --universe=bsd43 -o hello hello.c
bin/vax11-apsim --universe=bsd43 ./hello
```

## The one idea: two axes of "which UNIX"

"Which UNIX" is two independent questions, and the toolchain keeps them apart: the
**runtime era** (`--universe=ERA`, or the `VAX11_UNIVERSE` that `vax11-universe`
exports) and the **object format** (`--std=ERA`). Because they are separate, the
intermediate objects and the C library are **one universal format** — everything
links together — while only the *final executable* is converted to the target
era's native shape. Three coordinated halves make it work: `vax11-ld` stamps an
absolute `__univ` and writes the native format; the one `vax11-libc` dispatches on
`__univ` at run time for the few calls whose ABI moved; and `vax11-apsim` matches
the era's kernel personality. The universe names live in one table
(`src/common/universes.tsv`), so a name means the same thing everywhere.

## The tools

A full Berkeley pipeline — `cpp → pcc → c2 → as → ld`, driven by `cc` — plus the
matching binutils, the universal C library, the simulator, and the environment
selector:

| role | tools |
|---|---|
| compiler chain | `cc` `cpp` `pcc` `c2` `as` `ld` |
| C library | `libc` (one universal `libc.a` + `crt0`) |
| object inspection | `nm` `das` `objdump` `objread` `size` `strings` `addr2line` |
| object editing | `strip` `objcopy` `objedit` |
| archives | `ar` `ranlib` `lorder` `tsort` |
| execution / environment | `apsim` · `universe` |

The assembler, disassembler, and simulator share **one VAX ISA source of truth**
(the operand-signature tables in `src/common`), so `as` codegen, `das` decode, and
`apsim` execution agree on every instruction. Each tool has its own `README.md`
and `docs/` under `src/<tool>/`.

## Documentation

- **[Design](docs/design.md)** — the whole toolchain: the two-axis universe model,
  the shared ISA, the pipeline and object model, faithfulness, and bootstrap.
- **[User guide](docs/user-guide.md)** — build, quick start, choosing a universe,
  the pipeline by hand, running under apsim, and the full tool reference.
- **[Universe design](docs/libc-universe-design.md)** — the `__univ` mechanism in
  depth: one library for every era.
- Also under [`docs/`](docs/): the pcc lineage and the bootstrap notes.

## Layout

```
src/
  common/        one source of truth: the ISA tables (instrs, vaxisa.h), bit-exact
                 softfloat (vaxfp.h), the object/archive decoders (vaxobj.h,
                 vaxar.h), and the universe table (universes.tsv -> universe.h)
  vax11-*/       the tools, each with README.md + docs/{design,user-guide}.md
bin/             built binaries (git-ignored)
docs/            this design + user guide, and the cross-cutting design notes
```

## Build and test

```sh
make             # -> ./bin/vax11-*
make check       # every tool's suite + the deterministic apsim probe suite
make check-san   # the simulator under AddressSanitizer + UBSan
make clean
```

Requires a host C compiler as `cc` (gcc/clang); the vintage K&R sources build with
the flags in `src/common/config.mk`.

## Provenance

See [NOTES.md](NOTES.md) for which version of each tool was selected and why.
Sources are BSD-licensed (see [LICENSE](LICENSE)); the vintage Unix content the
tools operate on is under the Caldera ancient-Unix license.
