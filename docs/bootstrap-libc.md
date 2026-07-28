# A mini libc for bootstrapping the native toolchain

To build a native VAX toolchain we must first link `cpp`, `ccom` (pcc), `as` and
`ld` as VAX executables. This is what they need underneath.

The list is **measured, not guessed**: it is the undefined symbols of the four
built tools, with the compiler's fortify wrappers (`__printf_chk` and friends)
mapped back to the functions they stand for.

    nm -uD bin/vax11-cpp bin/vax11-pcc bin/vax11-as bin/vax11-ld

## The surface, by tool

| | cpp | pcc | as | ld |
|---|---|---|---|---|
| distinct libc entries | 18 | 24 | 33 | 21 |

The union is **47 functions**. `ccom` is the smallest of the four, which is
convenient: it is also the one that must exist before anything else can be
compiled.

## What it comes to

### System calls (10)

Everything else is built on these. In 4.3BSD they are `.s` stubs around `chmk`,
which `vax11-as` already assembles.

    open close read write lseek creat unlink chmod stat sbrk

Plus process control: `exit`, `signal`.

`sbrk` is the one to implement first — `malloc` is written on top of it, and
three of the four tools allocate before they do anything else.

### stdio (19)

    fopen freopen fdopen fclose fflush
    fread fwrite fgetc getc ungetc fputc putc fputs puts putchar
    printf fprintf sprintf vfprintf
    setbuf fileno
    stdin stdout stderr

4.3BSD's own stdio is in `lib/libc/stdio` and already compiles with our
toolchain — 34 files, all clean — so this is mostly a linking exercise rather
than new code. It needs `filbuf`/`flsbuf` and the `_iob` array, which are in
that same directory.

### string and memory (11)

    strcmp strncmp strcpy strncpy strlen strdup rindex
    memcpy memcmp memset

`strdup` is a host-port artifact in `ld` and can be dropped; the rest are in
4.3's `lib/libc/gen` (as `.s` files for the VAX, hand-written for speed) and in
`compat-4.1`.

### stdlib (7)

    malloc calloc realloc free
    strtol strtod qsort abort

`strtod` matters more than it looks: `ccom` uses it to fold floating constants,
so its accuracy is the accuracy of every `double` literal the compiler sees.
4.3's `atof.c` is the reference.

### ctype (1 table)

    isalpha isdigit isspace isupper islower isalnum ispunct

A single 128-entry table plus macros, in `lib/libc/gen/ctype_.c`. Trivial, and
`cpp` and `as` both need it.

### setjmp (2)

    setjmp longjmp

Only `ccom` uses them, and they are **not optional**.  `trees.c` sets a jump
buffer around constant folding and the `SIGFPE` handler longjmps back into it:
the compiler folds floating constants using the HOST's arithmetic, so an
overflow in the source being compiled arrives as a trap in the compiler, and
this is how it recovers and reports it instead of dying.

That makes the trio `signal` + `setjmp` + `longjmp` a single dependency, and it
has to work before any source containing a large floating constant can be
compiled.  The VAX versions are assembly and short.

## Do these numbers hold across the universes?

**No.** Seven of the twelve primitives have the same number everywhere; five do
not, and two of those do not exist at all on some systems.  Checked against
`src/vax11-apsim/docs/syscalls/numbers.tsv`, which carries 21 universes.

Stable in all 21 — safe to hard-code:

| call | number |
|---|---|
| `exit` | 1 |
| `read` | 3 |
| `write` | 4 |
| `open` | 5 |
| `close` | 6 |
| `unlink` | 10 |
| `chmod` | 15 |

The other five:

| call | 3BSD, 4.1, SysIII | 4.2–4.3, Ultrix | 4.3-Reno, 4.4, Net/2, NetBSD |
|---|---|---|---|
| `stat` | 18 | 38 | 188 (NetBSD keeps 38 as `compat_43_stat43`) |
| `lseek` | 19 | 19 | 199 |
| `creat` | 8 | 8 | **gone** |
| `sbrk` | **absent** — `break` is 17 | 69 | 69, and `break` 17 also present |
| `signal` | 48 | **gone** — `sigvec` 108 | **gone** — `sigaction` 46 |

### What that means for the mini libc

`creat` and `signal` are the two that vanish, and they are unequal problems.

`creat` needs no dispatch at all: `open(path, O_CREAT|O_TRUNC|O_WRONLY, mode)`
is equivalent and `open` is 5 on every one of the 21.  Write it that way once
and the question disappears.

`signal` is the awkward one, because it is three different interfaces rather
than three numbers — `signal`, `sigvec` and `sigaction` take different
arguments and different structs.  It is also the one `ccom` cannot do without,
since `SIGFPE` plus `longjmp` is how constant folding recovers.  This wants a
per-universe shim with three implementations, and it is worth writing early
because everything else can be tested without it and this cannot.

`sbrk` versus `break` is a two-way choice with both available on most systems;
`stat` and `lseek` are plain number differences.  All three fit a table keyed
by universe, which is the same shape apsim already uses.

### The cheaper alternative

A mini libc that targets ONE universe needs no dispatch at all, and 4.3BSD
is the obvious choice: it is what pcc was written for, what the 137 libc files
here come from, and its numbers are the middle column above.  Portability
across universes is a second-stage goal, and the table above is what it
will cost when the time comes.

## What is NOT needed

Worth stating because it is most of libc: no `printf` floating-point
conversions beyond what `%g` in diagnostics needs, no networking, no `stdio`
positioning beyond `lseek`, no locale, no `getenv`, no directory reading, no
`fork`/`exec`. The tools are batch filters over files.

## Order of work

1. **`sbrk` and `malloc`** — nothing else starts without them.
2. **`write` and the `_iob` write path** — enough for diagnostics, which is
   enough to debug everything after.
3. **string, memory, ctype** — small, and 4.3 has VAX assembly for most.
4. **the rest of stdio** — the largest piece, but existing 4.3 source.
5. **`strtod`** — last, and worth its own tests, since a wrong one miscompiles
   floating constants silently.

## The shortcut worth considering first

`ccom` needs 24 entries and no file I/O beyond `stdin`/`stdout`. If the goal is
to prove a native compiler runs at all, `ccom` alone against a hand-written
`sbrk`/`malloc`/`write`/`ctype`/`string` core — perhaps 15 functions — gets
there well before a complete stdio does, and `cpp` output can be fed in from
the cross toolchain in the meantime.


## Status: stage 2 builds and runs

`src/vax11-libc/tools/bootstrap-3bsd.sh` compiles 3BSD's own pcc with the cross
toolchain into a VAX executable and it runs under apsim.  46 objects: 16 for the
compiler, 16 of libc, 10 syscall stubs generated from the universe table,
crt0, cerror, sbrk, and two stubs for entries 3BSD's tree does not carry as
source here (`abort`, `gtty`).

It parses C and emits correct VAX assembly, then stops during code generation:

    f(){}                        ok
    f(){ return; }               ok
    int g;                       ok
    f(){ int x; }                ok
    f(){ return 1; }             compiler error: cannot reclaim
    f(a) int a; { return a; }    compiler error: cannot reclaim

Anything with a VALUE fails; anything without one works.  The error is
`allo.c:353`, reached when the search over `respref[]` finds no result shape
matching the cookie.  `respref` itself is emitted correctly -- twelve longwords
with the `0,0` sentinel -- so the table is not the problem and the fault is in
`tshape`, `match`, or a table they consult.

This is a miscompilation somewhere in the sixteen compiler sources, since the
same source compiled by the same cross compiler works when run on the host.
Narrowing it means bisecting which object is at fault: compile fifteen of them
with the cross compiler and one differently, or instrument `tshape` to print the
shape it was asked for and compare against the host build.  That is the next
piece of work and it is a real one, not a loose end.

### It bootstraps, and it is stable

    stage 1   our cross vax11-pcc (CSRG source, runs on the host)
    stage 2   3BSD pcc compiled by stage 1        94897 bytes
    stage 3   3BSD pcc compiled by stage 2        95853 bytes   (under apsim)
    stage 4   3BSD pcc compiled by stage 3        95853 bytes   (under apsim)

    stage 3 vs stage 4:  all 16 assembly files identical
                         binaries BYTE-IDENTICAL

Stage 2 and stage 3 differ, and should: stage 2 was built by the CSRG compiler
and stage 3 by 3BSD's, which are different compilers making different code.  The
fixpoint is stage 3 against stage 4 -- a compiler compiled by itself producing
exactly itself -- and that is the traditional test of a stable bootstrap.

### The bug that had to be fixed first: `&=` emitted no code

Bisected from the stage-2 failure.  The emitted loop for

    REGLOOP(j){ busy[j] &= ~TBUSY; }

was an empty loop -- counter, compare, increment, branch, and no body.  So the
"temporarily busy" bit is never cleared, `tshape` then refuses every register
because `busy[r] <= 1` is false, and the search in `allo.c` dies with
`cannot reclaim`.

Minimal, and specific to one operator:

    int b; f(){ b &= 7; }                 no instructions at all
    int b; f(){ b |= 7; }                 fine
    int b; f(){ b ^= 7; }                 fine   (+= -= *= <<= >>= all fine)
    int a[16]; f(){ a[0] = a[0] & ~7; }   fine

`&=` alone, and silently -- no diagnostic.  The VAX has no AND instruction, so
`a &= b` has to become `bicl` with a complemented operand, which is why this is
the one that needs special handling and the one that is broken.

`vax/table.c` is IDENTICAL to the CSRG original ignoring whitespace, so the
reformatting did not cause it; the `ASG AND` entry accepts only `SAREG` on the
left, and a global variable is a NAME.  Whether the fault is that table entry or
the pass that should have loaded the left side into a register first is the next
thing to find.

**This weakens the "137/137 libc files compile clean" result** and the weakening
should be stated plainly: clean meant the compiler exited zero, not that the
code is correct.  14 of those 137 files contain `&=` -- `_flag &= ~_IONBF` in
stdio, `sg_flags &= ~ECHO` in gen -- and every one of those statements was
silently dropped.  The files compile; they would not work.

### Bootstrapped, stable, from source only

Three eras, each built from its own sources with its own yacc, no vendor
binaries anywhere:

| release | stage 3 | stage 4 | stage 3 == stage 4 |
|---|---|---|---|
| 32V    | 95454  | 95454  | byte-identical |
| 3BSD   | 95942  | 95942  | byte-identical |
| 4.0BSD | 102517 | 102517 | byte-identical |
| 4.1BSD | 102517 | 102517 | byte-identical |
| 4.2BSD | 118340 | 118340 | byte-identical |
| 4.3BSD | 132771 | 132771 | byte-identical |

Every one built from unmodified distribution sources with no hand-written
stubs.  4.0 and 4.1 produce identical compilers because their pcc and libc are
the same code.


4.0 and 4.1 produce byte-identical compilers, which is not a mistake in the
table: their pcc and their libc are the same code at this level, and their
syscall numbers agree on all 58 calls.

Stage 2 is the release's pcc built by our cross toolchain; stage 3 is it built
by stage 2; stage 4 by stage 3.  Stage 2 differs from 3 because a different
compiler produced it.  Stage 3 against stage 4 is the fixpoint, and it holds in
all three.

Nothing in `~/bsd` or `~/unix` is modified -- checked, not assumed.  Everything
compiled comes from the distribution as shipped; the only files written by hand
are the driver scripts.  An earlier version used hand-written stubs for `abort', `gtty' and, in 4.2,
`errno'.  All three were unnecessary and all are gone.  `abort.s` is in every tree; `gtty` is in `gen/stty.c`, which a search for
`gtty.*` cannot find because the file is named after the other call it defines;
and 4.2's `errno` is a plain `int errno;` in `gen/perror.c`.  All three were
found by grepping for the SYMBOL, which is what a filename search cannot do.

4.3 needs its include tree spelled two ways.  `<machine/...>` and `<vax/...>`
both resolve into sys/vax, and setjmp.s asks for the second: without it UPAGES
and NBPG stay unexpanded, the assembler sees undefined symbols inside an
address expression, and reports a relocation error that says nothing about a
missing header.  4.3 also wants -DONEPASS, without which reader.c preprocesses
to a switch with two default labels.

4.2 needs two more things the older releases do not: `writev`, because its
`perror` uses it, and `udiv`/`urem` -- the unsigned divide helpers pcc calls
rather than inlines.  Those are the compiler-support routines this document
warns are not libc, and 4.2 is the first release here that needs them.

Each needs its own yacc first: the shipped `cgram.c' reads AT&T yacc's external
tables (yyexca, yyact, yypact, yypgo, yyr1, yyr2, yychk, yydef), no modern yacc
emits those names, and bison's own output declares tokens with an enum that a
1978 compiler cannot parse.  So yacc is built from y1-y4.c, run under apsim on
cgram.y, and the `:yyfix' split produces rodata.c.  For 32V the source-built
yacc's output is byte-identical to the 1979 /usr/bin/yacc in the distribution,
which is a useful check on the compiler that built it.

### 4.4BSD cannot be bootstrapped this way

It needs a compiler with `long long`, and pcc does not have one.  4.4's
`<sys/types.h>` opens with

    typedef	unsigned long long u_quad_t;	/* quads */
    typedef	long long	quad_t;

and pcc answers `illegal type combination`.  That header is included by 112 of
libc's 367 files and by pcc's own sources, so the failure is not a corner: the
compiler cannot compile the system whose headers it would have to read, nor
itself on that system.

4.4 does still ship pcc, under `old/pcc` -- ccom.vax, mip, c2.vax and all --
which is what makes the question worth asking rather than assuming.  But
`usr.bin/cc` is gcc by then, `usr.bin/cpp` is a shell script wrapping gcc's,
and the headers moved to a dialect pcc predates.  pcc is kept in that tree as
history, not as a working compiler for it.

So the pcc line ends at 4.3.  Bootstrapping 4.4 means bootstrapping gcc first,
which is a different and much larger job: gcc needs a working C compiler that
handles ANSI C to build at all, so the chain would be pcc -> an ANSI-capable
compiler -> gcc, and the middle step is the whole problem.

### Can gcc be bootstrapped instead?

Probably, and 4.4 ships what is needed: `usr/src/contrib/gcc-2.3.3`, 112 files
and 273k lines, with `config/vax.c` and a 57k `config/vax.md`.

gcc 2.x was written to be built BY a K&R compiler -- that is what the `PROTO()`
macro is for, `ARGS` under `__STDC__` and `()` otherwise -- and it holds up when
tested rather than assumed.  Compiled with our 1990 pcc, as shipped:

    66 of 112 compiled
    10 rejected by pcc
    36 failed in cpp

and the failures are not dialect.  29 of the 36 are `insn-config.h`, the rest
`insn-codes.h`, `insn-flags.h`, `insn-attr.h` -- all GENERATED, by programs gcc
builds first and runs on the machine description.  Of the eleven generators,
eight compile straight away; `genattrtab` and `genextract` want `insn-config.h`,
which `genconfig` produces, so they come in the second round.  That is precisely
the order gcc's own build uses.

The ten pcc rejections are `crtstuff`, `enquire`, `floatlib` and friends --
target startup, a configuration probe, and soft float for machines without an
FPU.  None is part of cc1 on a VAX.

Attempted, and it gets a long way:

  * `tm.h` -> `config/vax.h`, `config.h`/`hconfig.h` -> `config/xm-vax.h`, and
    rtl.c, obstack.c and eight generators compile with pcc immediately.
  * genconfig, gencodes, genflags, genattr, genemit, genoutput, genpeep,
    genrecog, genextract and genattrtab all LINK against the 4.3 libc and RUN
    under apsim on `config/vax.md`, producing every generated file:

        insn-config.h  269      insn-emit.c     26941
        insn-codes.h   3076     insn-output.c   56387
        insn-flags.h   11877    insn-recog.c    64072
        insn-attr.h    180      insn-extract.c   9829
        insn-attrtab.c 293      insn-peep.c       440

  * every one of those generated files compiles with pcc -- that was the
    largest unknown and it is answered.
  * with the generated headers present, 99 of gcc's 112 sources compile.  All
    49 cc1 objects and all 9 C front-end objects assemble.

cc1 does not link yet, and the reason is configuration rather than dialect.
The distribution ships `tm.h` as a symlink to `config/hp3bsd.h` -- 4.4 built
gcc for the HP300 -- and `#include "tm.h"` searches the INCLUDING FILE's
directory first, so that m68k header wins over a VAX one placed in the build
directory no matter what -I says.  final.c therefore sees m68k's
`NOTICE_UPDATE_CC(EXP,INSN) notice_update_cc (EXP, INSN)`, a call to a function
the VAX back end does not have, where vax.h would have expanded it inline.

The fix is what gcc's own build does: compile in a directory that holds the
configured headers, with the sources reached so that directory wins.  That has
not been done here.

### V7 / 32V

32V is not on this machine -- no sources, no row in the syscall table, and apsim
has no 32V universe.  What it does have is `v7', and 32V is the VAX port of
V7 with the same kernel interface, so that is the universe to use.

V7's numbers were added to numbers.tsv by extracting them from V7's OWN libc
stubs, which write them as `.lseek	= 19.' in PDP-11 assembler.  48 calls.  Of
the 43 that 3BSD also has, **all 43 are identical** -- 3BSD kept 32V's interface
unchanged, which is the historical claim and now a measured one.

So the bootstrap needs nothing new for V7/32V.  The generated stubs are
byte-identical to the 3BSD ones apart from the comment naming the universe,
and:

    stage 3 compiling all 16 sources under APSIM_KERN=v7
      -> 16 of 16 identical to the 3bsd run

    stage 3 vs stage 4 under v7 -> agree

`sbrk` is reported absent for V7, correctly: V7 has `break` (17) and no sbrk
syscall, exactly as 3BSD does, and 3BSD's sbrk.s builds one on top of it.

A cross-built native 32V `ccom` mis-compiles its own `pftn.c` (a dropped `movl`
opcode in `_upoff`/`_oalloc`) on some object layouts. That was root-caused to a
latent out-of-bounds read in 32V's own `toreg()` -- not our tools, not apsim --
and closed; see [`32v-toreg-garble.md`](32v-toreg-garble.md).

### What this does NOT test

Our pcc is ANSI now and pcc is a K&R compiler, so ours can never compile itself.
The native build uses the ORIGINAL 3BSD sources, which is normal for a cross
bootstrap -- but it means a stage-2/stage-3 comparison would be testing 3BSD's
pcc for stability, not ours.
