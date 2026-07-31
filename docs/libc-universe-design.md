# Universes in the bootstrap libc

> **Status (implemented).**  This document began as a design for selecting a
> universe at link time by shipping a *different* library per era.  During
> implementation that collapsed to something simpler and stronger: **one
> `libc.a`**, in which the few routines whose ABI moved **dispatch at run time**
> on a single flag the linker stamps.  The sections below describe what is
> built; a couple that describe the abandoned three-archive model are marked.

## Purpose

`src/vax11-libc` is a small, coherent K&R C library capable of hosting native
VAX tools such as the target release's own `as`, `cpp`, `pcc` and `ld`.  Most
of the implementation is shared, but the kernel boundary is not: syscall
numbers, argument conventions, flags, error numbers and returned structures
vary across the UNIX universes that apsim runs.

This document defines how ONE libc -- one source tree and one `libc.a` --
supports those universes without guessing the kernel at run time.

The central decision is:

> The universe is chosen when a program is **linked**.  `vax11-ld --universe`
> stamps the era id into the executable as an absolute symbol `__univ`; `crt0`
> copies it into a cell the C library reads.  The handful of routines whose ABI
> moved between releases branch on `__univ` -- a **runtime if** on a link-time
> constant.  No libc routine *probes* the kernel (e.g. by trial syscalls) to
> identify it; it reads the flag the linker already recorded.

The measurement that makes one library right: across 32V, 3BSD, 4.2BSD and
4.3BSD only four syscall NUMBERS ever move, and between 32V and 3BSD none do.
The divergence is small and localized, so a per-era library would be almost
entirely duplication.  One library with a few `__univ` branches is the whole
kernel boundary.

### Fidelity

Where a call's behavior moved, the library keeps **every era's actual code**,
selected by `__univ`; it does not pick one implementation and "fix" the others.
The worked example is `longjmp`: 32V shipped it reading the value argument after
restoring `ap`, so it returned garbage, and 3BSD moved the read earlier.  Both
are in the library; under `--universe=32v` `longjmp` is still broken, on
purpose, and the suite asserts it.  A bug that was real in an era is part of
that era's ABI.

This libc is an xdev bootstrap runtime.  When a complete historical target
tree supplies its own libc, the bootstrap should prefer that target libc for
the final native tools.  The xdev libc remains useful for probes, incomplete
trees, and the first link needed to get target tools running.

## Why selection cannot be inferred safely

There is no historical cross-UNIX syscall that reports the active syscall
table.  Identification interfaces are themselves universe-specific:
System III has `utssys`, Ultrix has `getsysinfo`, later BSD has other
interfaces, and early 32V/BSD has no reliable query.

Trial syscalls are unsafe because a number can name two valid but unrelated
operations.  For example, number 62 is `fstat` in 4.2BSD and `fcntl` in System
III.  A probe can therefore consume arguments using the wrong layout or even
change process state.  The same problem occurs in less visible forms with
`open` flags, signal semantics, errno values and structures.

The intended universe is already known when linking.  Recording that decision
is simpler and deterministic.

## Components

There is one `crt0.o` and one `libc.a`, built once and linked for every
universe.  (The original design shipped three files per era --
`crt0-UNIVERSE.o`, `libc-common.a`, `libc-abi-UNIVERSE.a`.  That is abandoned:
the ABI edge turned out small enough to carry in the one library.)  The source
tree is split only by *what kind* of code a file is, not by universe:

```text
common/gen, common/stdio   ABI-independent C: malloc, string, ctype, qsort,
                           the stdio buffering and formatting core.
common/sys                 the kernel boundary -- but shared.  The pure syscall
                           stubs are GENERATED from the numbers table; cerror,
                           sbrk and the routines whose ABI moved (setjmp/longjmp,
                           fork, wait, signal, creat) are hand-written and branch
                           on __univ.
common/csu                 crt0/mcrt0 -- copy __univ into the cell libc reads.
include                    the matched header set.
```

Headers and libc are a matched unit.  A target tree's `stdio.h` must not be
used with the xdev `_iob` implementation, nor may an xdev `stat.h` be combined
with an unadapted target `stat` veneer.  (The `struct stat` LAYOUT is itself a
per-era divergence still carried in the header, not yet in a `__univ` branch --
see the open items at the end.)

## Universe identifiers

The id is `__univ`'s value.  It is **apsim's kernel id** -- the same numbering
`vax11-apsim` uses for `VAX11_UNIVERSE` -- so the linker and the simulator agree,
and a libc `__univ` branch and an apsim `Kern` test read the same constant:

```text
 3   System III        42   4.2BSD (Ultrix rides on it)
 5   System V R2        43   4.3BSD / Tahoe / Net1 (Reno and Net/2 ride on it)
 7   V7 / 32V           44   4.4BSD
30   3BSD              201   OpenBSD a.out/ELF  (202 = 64-bit time_t)
41   4.0 / 4.1BSD      210   NetBSD a.out       (211 = ELF 1.6-5.x, 212 = 6-10)
```

These are ABI once emitted by a released linker, and they live in ONE place:
[`src/common/universes.tsv`](../src/common/universes.tsv).  `mkuniverse.py`
generates [`src/common/universe.h`](../src/common/universe.h) from it -- named
`UNIV_*` id macros plus X-macro tables (`UNIVERSE_TABLE`, `UNIVERSE_ALIASES`) --
and vax11-ld, vax11-apsim and vax11-universe include that header while
`tools/mkstubs.py` reads the tsv directly.  **Adding a universe is adding a row.**
Canonical names are period-free (`bsd42`, not `4.2bsd`); period and historical
spellings (`4.2`, `4.2bsd`, `v7`, `ucb`, `nbsd`, …) are accepted input aliases.

Old object formats restrict externally visible names to eight characters, so
the linker-defined symbol is `__univ` (the assembler name).  `crt0` copies it
into the C-visible cell `__univ` (assembler `___univ`), which the library reads.

## Linker behavior

`vax11-ld` selects the universe with `--universe=NAME` or `-u NAME`:

```sh
vax11-ld --universe=32v ...
vax11-ld -u bsd43 ...
VAX11_UNIVERSE=sys3 vax11-ld ...      # env default; an explicit flag wins
```

`--universe` does exactly one thing: **define `__univ`.**  It does not pick a
format, an alignment, a startup object or an archive path -- one `crt0` and one
`libc.a` serve every era.  When no `--universe`/`-u` is on the command line ld
takes the one `VAX11_UNIVERSE` names (what `vax11-universe` exports), so an
activated universe links correctly without repeating the flag.

Object-format *rounding* is a separate axis: `--std=NAME` sets the data-page
rounding the INPUT objects were assembled with (it must match the `vax11-as
--std` that produced them).  It is deliberately NOT folded into `--universe`:
our objects are round-0, and you can link them for any runtime universe, so
"which era's objects" and "which universe it runs in" stay independent.

The linker treats `__univ` as a synthesized absolute definition.  A reference
such as `$__univ` in `crt0` is fully relocated into the executable; the symbol
does not have to survive stripping.

If an input object also defines `__univ` and its value disagrees with the
selected universe, the link fails -- an executable whose libc boundary and
recorded identity disagree would be worse than an error.

## `crt0` behavior

There is no probing in `crt0`.  It copies the linker's constant into the cell
the library reads, before calling `main`:

```asm
        .globl  ___univ

start:
        .word   0
        movl    $__univ,___univ    # $__univ is the linker's value; ___univ the cell
        # establish argc, argv, envp
        # call main
        # call exit
```

`___univ` is a plain `int` (`__univ` in C).  Most calls still bind directly --
the stable syscall stubs are ordinary `_read`, `_open`, `_close` and pay
nothing.  Only the routines whose ABI actually moved read `__univ` and branch;
that cost falls on `stat`, `fstat`, `wait`, `fork` and `longjmp`, not on the
common path.  This replaces the original plan's "no runtime dispatch at all":
the branch is cheap, and it is what lets one library serve every era.

One `crt0` serves all universes (and `mcrt0` likewise for profiled builds); they
differ in nothing, because the only per-era input is the value ld stamps.

## apsim coordination

`vax11-apsim` already selects a syscall universe through `VAX11_UNIVERSE`.
The universe session should set both tools consistently:

```sh
VAX11_UNIVERSE=bsd43
vax11-cc hello.c
vax11-apsim a.out
```

The tools interpret the shared universe as follows:

```text
vax11-as     assembler dialect/object conventions
vax11-ld     executable layout, startup, libc ABI and __univ
vax11-apsim  syscall/structure universe
```

For compatibility, `VAX11_UNIVERSE` remains an explicit simulator override.
If both variables are present and disagree, apsim should warn or fail under a
strict option.  The initial implementation need not add startup registers,
private syscalls or a modified a.out header.

Automatic apsim detection from `__univ` is optional future work.  Since an
absolute symbol may be stripped, a durable executable marker would require a
defined xdev note/trailer format.  Session coordination is sufficient for the
first implementation.

## Syscall implementation

The pure stubs -- the ones that are nothing but `chmk` and an error check -- are
**generated** from `src/vax11-apsim/docs/syscalls/numbers.tsv` by
`tools/mkstubs.py`, for the set of universes the library serves.  A universe
is a column in that table, not a directory of files.  The generator does more
than name-to-number: given the universe SET, for each stub it either

* emits a plain stub, when the number is the same everywhere it exists; or
* emits **one stub that dispatches on `__univ`**, when the number moved.  The
  moves are monotonic in `__univ` order, so this is a threshold chain
  (`cmpl ___univ,$42; ... chmk $18 / chmk $38` for `stat`).

So the number-movers fall out of the table: `stat` (18→38) and `fstat` (28→62)
are dispatched *by the generator* the moment 4.2BSD is in the set.  Each
generated stub was checked to disassemble identically to the hand-written one it
replaced.

Calls with real logic beyond a number are hand-written in `common/sys` and, where
they moved, branch on `__univ` themselves:

```text
wait        number moved 7->84 at 4.2; the r1->status tail is unchanged
fork        child/parent test rewritten between 32V and 3BSD
setjmp/longjmp   the value-after-ap bug fixed at 3BSD
signal      which kernel call signal() wraps moved: the classic signal(2) trap
            (48) below 4.2; sigvec(108) for 4.2 onward -- the reliable-signal call
            real 4.x signal() used, and the one that survives Net/2 renumbering
            signal(48) into sigprocmask; sigaction on OpenBSD, __sigaction_
            sigtramp on NetBSD.  Because sigvec is uniform across the 4.x lineage
            it needs no way to tell Reno (id 43) from plain 4.3 (43).
creat       OpenBSD dropped creat(2); the wrapper issues open(O_WRONLY|O_CREAT|
            O_TRUNC) there, the real trap everywhere else
sbrk        NOT a mover -- the break is syscall 17 in every era, 4.3 included;
            the table's "sbrk 69" is an unused sysent slot, not what libc calls
```

Still open (header/marshalling work, not number work):

```text
stat/fstat  the returned STRUCTURE moved with the number; the library dispatches
            the NUMBER and apsim's shaped syscall handlers marshal the struct on
            the kernel side, so the header's single layout is the remaining piece.
open/errno  flags and errno values differ BSD vs System V.
```

`cerror` owns raw-kernel-to-libc errno conversion.  A stub must not expose the
selected kernel's numeric errno accidentally through the common libc ABI.

## Target-tree bootstrap

The target release's own `as` and `pcc` are the bootstrap targets; the xdev
tools merely cross-compile and link them.

The build order is:

```text
1. locate the selected target source tree and headers
2. read its original build metadata and generate yacc-derived sources
3. cross-compile target as/pcc objects
4. inspect their undefined symbols
5. resolve providers from the target tree's own libc
6. use xdev libc ABI members only as explicit fallback
7. link target tools with the selected universe
8. run them under the matching apsim universe
9. rebuild target tools and then the target's complete libc natively
```

The original target libc is preferred because its headers, `_iob`, structures
and quirks match the target sources.  The xdev libc is not a silent substitute
for a missing System V or Ultrix member.  Such fallback must be requested and
the resulting executable must still have one explicit runtime universe.

Undefined-symbol closure is iterative:

```text
command objects
      -> undefined symbols
      -> select defining libc members
      -> add their undefined symbols
      -> repeat until stable
```

Mandatory objects such as `crt0`, `cerror`, generated parser tables and
release-specific assembly are declared by a target manifest rather than found
only through symbol closure.  For old one-pass archive linkers, initial
bootstrap links may list objects explicitly; historical archives can later be
ordered with `vax11-lorder | tsort`.

## Implementation stages

Done:

1. **`--universe` in `vax11-ld`** -- synthesizes the absolute `__univ` from the
   apsim-aligned id; conflicting input definitions fail the link.
2. **`crt0`/`mcrt0` copy `__univ`** into `___univ` and run the normal startup.
3. **One universal libc** -- the per-era `abi/` trees collapsed into `common`;
   `longjmp` and `fork` dispatch on `__univ`, keeping each era's real code.
4. **Generated stubs** -- the pure stubs come from the numbers table, with the
   number-movers auto-dispatched.
5. **Every universe apsim can host** -- System III/V, 32V through 4.4, the
   Research editions, NetBSD and OpenBSD (23 of them) -- hosts C from the one
   `libc.a`, each under its apsim kernel (`make check-all`).  `signal` wrapping
   `sigvec` for 4.2+ is what closed the last functional gap (Net/2, Reno, 4.4).

Next:

6. `struct stat` byte-for-byte layout -- header/marshalling work, split between
   the library (the number) and apsim's shaped handlers (the struct).
7. System III/System V translations, especially `open` flags, signals, errno.
8. Ultrix and NetBSD, once their target bootstrap is in scope.
9. A `VAX11_UNIVERSE` session variable shared with apsim, and apsim/ld conflict
   diagnostics.  A durable executable note only if running binaries outside an
   activated universe proves confusing.

## Acceptance criteria

For each supported universe:

* a K&R program links with the universe's default `crt0` and libc;
* `__univ` has the intended value during libc initialization;
* the executable runs under the matching apsim universe;
* file I/O, allocation, errors, `stat`, signals and stdio pass ABI-specific
  tests;
* target `as` assembles a probe whose object matches the target release;
* target `pcc` compiles that probe through target `as`;
* a self-hosting stage reaches a stable compiler output;
* selecting a conflicting linker standard, libc ABI or apsim universe
  produces a visible diagnostic rather than a subtly incorrect executable.

The result is one maintainable K&R libc implementation with explicit ABI
edges, not one accidental “universal” collection of hard-coded syscall
numbers.
