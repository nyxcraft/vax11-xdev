# Provenance & selection notes

This project is a clean split-off of three host-side VAX-11 tools that previously
lived tangled inside the full BSD PCC cross-toolchains under `~/vax*-toolchain`.
Each tool here is the **best available version**, chosen after reviewing every
candidate copy and branch. All three were trial-built and verified end-to-end
before import (see "Verification" below).

## On the name

The project is **`vax11-xdev`**. The working checkout it grew up in is a
directory called `vax11-unix-xdev`, and that directory keeps its name — it is
where the tools live on one machine, not what they are called. Anything that
identifies the project (the README title, the docs site, the repository URL,
the Apache mount at `/vax11-xdev/`) uses `vax11-xdev`; anything that is a
filesystem path still says `vax11-unix-xdev`, because that is the path. Please
do not "correct" one to match the other.

## Candidates reviewed

| Repo                        | Has as/das/apsim? | Notes |
|-----------------------------|-------------------|-------|
| `vax-bsd41c-toolchain`      | no                | notes only |
| `vax-bsd42-toolchain`       | `as` only         | native BSD `as` inside a full userland build |
| `vax-rogue54-toolchain`     | `as` only         | same |
| `vax11-bsd41-toolchain`     | **yes**           | git repo; branches `main` and `vax-softfloat-gh-floating` |
| `vax11-bsd43-toolchain`     | **yes**           | not a git repo; `as`/`das`/`vaxisa` byte-identical to bsd41's softfloat branch |

The `vax11-bsd41-toolchain` **`vax-softfloat-gh-floating`** branch is far ahead of
`main` — it completes the VAX scalar instruction set, adds VAX vector support, and
eliminates all host floating point (softfloat everywhere). That branch is the base
for `as` and `das`.

## Selected version of each tool

| Tool  | Imported from | Rationale |
|-------|---------------|-----------|
| **as**    | `vax11-bsd41-toolchain` @ `vax-softfloat-gh-floating` (tip `ad136bc`), byte-identical to `vax11-bsd43-toolchain/as` | Most complete ISA; all-softfloat; vector support. |
| **das**   | same branch (byte-identical in both toolchains) | Same advanced branch; single shared operand model. |
| **apsim** | `apsim.c` from `vax11-bsd43-toolchain` (working tree); `apsim_exec.h` from `vax11-bsd41-toolchain` @ same tip | See below. |

### Why bsd43's `apsim.c`

bsd43's `apsim.c` is a **strict superset** of bsd41's. It keeps everything bsd41
has (including the `APSIM_EPOCH` guest-clock pin) and adds the 4.3BSD syscalls that
later binaries need:

- `select` (93), `gettimeofday` (116), `getdtablesize` (89)
- `dup2` (90), `fcntl` (92), `writev` (121), `rename` (128)
- `vfork` (66), `wait` (84), `setreuid`/`setregid` (126/127)
- `TIOCGWINSZ` (curses window-size query)
- an unknown syscall now returns `EINVAL` gracefully instead of `die()`-ing.

### Why bsd41's `apsim_exec.h`

The two toolchains' `apsim_exec.h` are **identical in code**; bsd41's keeps a 6-line
comment documenting the "variable bit-field size 32" fix (`extv`/`extzv` with
`size==32` must not mask to 0). Taking bsd41's copy preserves that documentation at
zero code risk.

## Shared code = single source of truth

`src/common/` holds the pieces genuinely shared across the tools, so the opcode
table is never duplicated:

- `instrs` + `instrs.esc` — the VAX operand-signature tables. `as` reads them
  directly; `das`/`apsim` reach them via `vaxisa.h`. These are left **byte-faithful
  to the 1981 tape** — including the historical `mnegw` (0xae) destination-type typo
  (`ACCW+TYPL` vs `TYPW`), which is harmless to `as`/`das`. `apsim` corrects the
  index stride in its own private copy of the table at run time (see `initoptab`).
- `vaxisa.h`, `vaxfp.h`, `vaxatof.h`, `vaxatof41.h`, `a.out.h`, `pagsiz.h` —
  identical across bsd41/bsd43 (the bsd41 vs bsd43 `a.out.h` differ only in comment
  placement; the `struct exec` layout and macros are the same).

## Build flags (config.mk)

These are pre-ANSI (K&R) C sources. `src/common/config.mk` reproduces the original
toolchain's proven `COMPAT` set so they build on a modern host:
`-std=gnu89 -fcommon -fwrapv -fno-strict-aliasing` plus `-Wno-*` to silence the
expected old-style-declaration noise. `-fcommon` matters — the vintage headers rely
on pre-ANSI tentative global definitions merging across translation units, which a
modern default (`-fno-common`) would reject.

## Verification (all passed at import)

1. `make` builds all three cleanly.
2. `vax11-as` assembled a hand-written VAX program; `vax11-das` disassembled the
   result correctly (`movl`/`addl2`/`calls`/`subl3`, indexed/displacement modes,
   `.data` strings) — assemble→disassemble roundtrip.
3. `vax11-das` correctly decodes real 4.1BSD ZMAGIC (0413) executables.
4. `vax11-apsim` runs genuine 1981 4.1BSD VAX binaries with correct output:
   `basename /usr/src/foo.c .c` → `foo`; `rev` → reversed lines; `wc` and `sum`
   produce the expected counts; exit codes propagate.

## Not imported (out of scope)

The rest of the cross-toolchains — `libc`, `pcc`/`cc`, `ld`, `ar`, curses,
`rogue`, and the toolchain-wide Makefile — were intentionally left behind. Only the
three tools and their minimal shared headers are here.

## History

Seeded as a single clean commit (git history splicing from bsd41 was deliberately
skipped in favor of this provenance record). The upstream evolution lives in
`~/vax11-bsd41-toolchain` on the `vax-softfloat-gh-floating` branch.
