# Bootstrapping the gcc 2.3.3 toolchain under vax11-apsim

The question this answers: can the gcc toolchain shipped in 4.4BSD
(`usr/src/contrib/gcc-2.3.3`) be built for the VAX using only the tools in this
repository plus the unmodified BSD trees?

Yes.  gcc 2.3.3 self-hosts: stage 3 and stage 4 are byte-identical, the same
result shape as the six pcc releases in `bootstrap-libc.md`.  One real defect
turned up on the way, described at the end, and it is a property of the trees
rather than of anything here.

Nothing in `~/bsd` or `~/unix` was modified.  Working directory
`~/.cache/claude-vax11-apsim/gcc233/b2`.

### Which tree

Two were built, `~/bsd/4.4` and `~/bsd/4.4BSD-Lite1`, in that order.  The first
is full 4.4BSD -- it carries `usr/src/kerberosIV` -- and the Lite releases are
separate trees here.  Everything below was reproduced end to end on Lite1; the
two runs are compared at the end of this file.

The compiler source is the same in both.  `diff -rq` over all 652 files of
`contrib/gcc-2.3.3` reports exactly two differences, neither of them a cc1
source: `makefile`, and `cexp.c` -- which is Bison output for cpp's expression
parser, shipped pre-generated, 49872 bytes in Lite1 against 77452 in 4.4.  The
files the findings below rest on are byte-identical in 4.4, Lite1 and Lite2:

    lib/libc/locale/rune.c    47901c86ca1549fcb8195b9bf608bbad
    lib/libc/stdlib/strtod.c  515ea0016a6ad7329d0e653a7043d581
    contrib/gcc-2.3.3/cccp.c  19084ebce0937592...
    contrib/gcc-2.3.3/tm.h    -> config/hp3bsd.h

Neither Lite release fixes the malformed `__isctype` or gives `__dtoa` a VAX
case.

That gcc's `tm.h` points at the HP300 is not an accident of packaging.  Its
`makefile` says so, identically in both trees:

    # Currently support 'hp300', 'luna68k', 'sparc', 'mips-dec' architectures.
    .if ${MACHINE} == "hp300"
            rm -f tm.h; ln -s config/hp3bsd.h tm.h

The VAX is not a supported `MACHINE`, though `config/vax.h`, `config/vax.c` and
`config/vax.md` all ship.  The symlink in the distributed tree is the leftover
of an hp300 build.

## The configuration, which is where all the difficulty was

Every failure in this exercise was a configuration error, not a dialect or
code-generation problem.  Four of them, each found only by looking at what a
file actually resolved to:

**`tm.h` is a symlink to `config/hp3bsd.h`.**  4.4 built gcc for the HP300, and
`#include "tm.h"` searches the *including file's own directory* first, so that
m68k header wins over a VAX `tm.h` in the build directory no matter what `-I`
says.  `final.c` then sees m68k's

    #define NOTICE_UPDATE_CC(EXP,INSN) notice_update_cc (EXP, INSN)

a call to a function the VAX back end does not define, where `vax.h` would have
expanded it inline.  The fix is what gcc's own build does: a build directory
holding the configured headers, with the sources reached through it.  Here that
is a directory of symlinks to the distribution's `.c` files plus

    tm.h        -> config/vax.h
    config.h    -> config/xm-vax.h
    hconfig.h   -> config/xm-vax.h
    aux-output.c-> config/vax.c

**`__GNUC__` and `__STDC__` are not defined by `vax11-cpp`.**  gcc's own cpp
defines both; ours is the 1990 CSRG preprocessor and does not.  Two consequences,
both silent until something downstream broke:

  - 4.4's `<ctype.h>` selects its inline `__istype` on `__GNUC__`.  Without it
    the out-of-line copy in `locale/rune.c` gets compiled -- and that copy is
    malformed, carrying an ANSI prototype *and* a K&R parameter list on
    `__isctype`.  gcc rejects it correctly.  4.4's own build never reaches it,
    which is why the bug survived into both Lite releases untouched.
  - `recog.h` does `#ifndef __STDC__ / #define const`, which then collides with
    `<sys/cdefs.h>`.

**`cccp` was compiled against 4.4's `<sys/stat.h>` while running on 4.3's
`fstat`.**  `struct stat` differs, so `st_size` came back garbage, cccp sized
its read buffer from it, and every source file arrived truncated -- reported as
`unterminated comment` at the copyright block.  Headers and syscalls have to
come from the same release.

**`vax11-as` needs `--std=bsd43`.**  gcc emits `.dfloat`, one of the 4.1c+
directives, which the default 4.0/4.1 personality does not install.  None of
gcc's own 59 sources use it, so the bootstrap below is unaffected; 4.4's
`strtod.c` does.

## What runs

All ten generators compile with pcc, link against the 4.3 libc from `boot43`,
and run under apsim on `config/vax.md`:

| output | bytes | output | bytes |
|---|---|---|---|
| `insn-config.h` | 269 | `insn-emit.c` | 26941 |
| `insn-codes.h` | 3076 | `insn-output.c` | 56387 |
| `insn-flags.h` | 11877 | `insn-recog.c` | 64072 |
| `insn-attr.h` | 180 | `insn-extract.c` | 9829 |
| `insn-attrtab.c` | 293 | `insn-peep.c` | 440 |

Every generated file then compiles with pcc, which was the largest unknown.

## The bootstrap

59 sources make up cc1 plus the C front end.  Each stage compiles all 59 with
the previous stage's compiler.

| stage | built by | bytes |
|---|---|---|
| 1 | vax11-pcc | 923525 |
| 2 | stage 1 | 697922 |
| 3 | stage 2 | 697926 |
| 4 | stage 3 | 697926 |

    stage 2 vs stage 3   50 of 59 objects identical, 9 differ
    stage 3 vs stage 4   59 of 59 objects identical, binaries byte-identical

Stage 3 == stage 4 is the convergence that matters.  The stage-2/3 difference is
real and is explained below; it is register allocation only, and it is a
consequence of the defect in the last section rather than of a miscompile.

`-O` output is checked by running it, not by reading it: ANSI prototypes,
struct-by-value and `long long` compile, assemble, link and produce the right
answer under apsim, with the `long long` case reaching `__moddi3`/`__udivmoddi4`
in a libgcc built by cc1 itself.

## Built with the bootstrapped compiler

Things pcc could not compile, which is the point of having gcc at all:

  - **libgcc2** -- 13 routines including the 64-bit division helpers.  `vax.h`
    names the 32-bit ones `*udiv` and `*urem` literally, which are the 4.3 libc
    assembly routines, not libgcc's.
  - **GNU cpp** (`cccp.c` + `cexp.y`), 70984 bytes.
  - **Berkeley yacc** from `4.4/usr.bin/yacc`, 12 files, 97274 bytes -- needed
    because the host's `yacc` is bison, whose output uses `#elif` and
    `<limits.h>` and cannot be preprocessed by `vax11-cpp`.  yacc ran under
    apsim on `cexp.y` to produce the parser for cpp above.
  - **203 files of 4.4's C library** -- stdio, string, stdlib, locale, gen and
    `vax/gen`.  `bootstrap-libc.md` records that pcc cannot build 4.4 because
    `<sys/types.h>` has `typedef long long quad_t`; gcc builds it.

## The defect: gcc cannot emit a correct double constant on either C library

`config/vax.h`:

    #define ASM_OUTPUT_DOUBLE(FILE,VALUE)  \
      fprintf (FILE, "\t.%cfloat 0%c%.20e\n", ASM_DOUBLE_CHAR, \
                                              ASM_DOUBLE_CHAR, (VALUE))

Twenty significant digits, through the host's `printf`.  Neither C library in
these trees can do that on a VAX:

**4.3BSD** -- `printf` is hand-written VAX assembly, `vax/stdio/doprnt.c`, which
converts the fraction itself with packed decimal, `cvtlp r0,$9` for the leading
digits and `cvtlp r0,$8` for the trailing: 17 digits.  Measured on `10000.0`:

    %.17e  1.00000000000000000e+04     correct
    %.18e  1.000000000000000000e+04    correct
    %.19e  0.8446744073709551616e+04   wrong -- the digits are 2^64
    %.20e  0.07766279631452241920e+04  wrong

`ecvt` in the same library is correct to 20 digits; `doprnt` does not call it.
D-float carries a 56-bit mantissa, about 16.8 decimal digits, so 17 would
round-trip -- the request for 20 is what fails, not the precision available.

**4.4BSD** -- `printf` goes through David Gay's `__dtoa` in `stdlib/strtod.c`,
which self-configures:

    #if defined(i386) || defined(mips) && defined(MIPSEL)
    #define IEEE_8087
    #else
    #define IEEE_MC68k
    #endif

There is no VAX case.  The file has a full `#ifdef VAX` implementation and a
guard that rejects the combination, but nothing selects it, so on a VAX it reads
D-float bits as IEEE.  Measured: `%.20e` of `10000.0` prints `0e+00`, and gcc
emits `muld2 $0d0e+00`.

So the constant is wrong either way.  Hosted on 4.3 the compiler emits

    muld2 $0d0.07766279631452241920e+04,r0     /* should be 1.0e+04 */

**This is what makes stage 2 differ from stage 3.**  Bisecting the 59 objects --
link a cc1 whose objects are stage-1 except a swapped subset, compile the same
file, see which way the output goes -- lands on `global.c`, and inside it on
`allocno_compare`, which drives the register allocator's `qsort` through

    pri = (((double) (floor_log2 (n_refs) * n_refs)
            / (live_length * size)) * 10000);

Stage 1 is pcc-built and has a correct `10000.0`; stage 2 is gcc-built and has
`776.6279...`.  Different priorities, different allocation order, semantically
equivalent code.  Stage 3 inherits stage 2's corrupted constant unchanged, which
is why stage 3 == stage 4 converges.  Reduced to a standalone program, the same
arithmetic gives 105 under pcc and on the host (IEEE), 41 under gcc.

Fixing this needs either a `vax.h` that emits `.long` pairs instead of decimal,
or a libc with a working VAX `%e` -- neither exists unmodified in these trees.
It is consistent with the first finding above: the gcc in all three 4.4 trees is
configured for the HP300, and its VAX back end was not a target anyone built
there.

## Reproduced on 4.4BSD-Lite1

The whole thing was run again from `~/bsd/4.4BSD-Lite1`, in
`~/.cache/claude-vax11-apsim/gcc233/l1`: generators built with pcc from Lite1's
sources and run under apsim on Lite1's `config/vax.md`, then four stages.

All ten generated files come out byte-identical to the 4.4 run -- `insn-recog.c`
at 64072 bytes, `insn-output.c` at 56387, and so on down to `insn-attrtab.c` at
293.  So do all 59 stage-1 objects, which is what the identical sources predict.

    stage 1  vax11-pcc   923525      59/59 objects identical to the 4.4 run
    stage 2  stage 1     697918
    stage 3  stage 2     697922
    stage 4  stage 3     697922

    stage 2 vs stage 3   50 of 59 identical, 9 differ
    stage 3 vs stage 4   59 of 59 identical, binaries byte-identical

The nine that differ at stage 2/3 are *the same nine* as in the 4.4 run --
`c-decl c-typeck cse explow function insn-emit optabs stmt tree` -- and the
stage-3 compiler emits the same wrong constant,
`muld2 $0d0.07766279631452241920e+04`.  Same cause, reproduced independently.

Two things differ between the runs, both configuration rather than compiler:

**Lite1's VAX headers are userland-only.**  `sys/vax/include` holds `ansi.h
endian.h exec.h float.h limits.h profile.h reloc.h signal.h stdarg.h types.h
varargs.h` and nothing else; 4.4 additionally has `param.h cpu.h pte.h psl.h
trap.h reg.h vmparam.h mtpr.h pcb.h frame.h clock.h kdbparam.h`.  `getpwd.c`
includes `<sys/param.h>`, which needs `machine/param.h`, so it cannot be
preprocessed against Lite1's VAX headers at all.  Since cc1 is hosted on 4.3
the right answer is to use 4.3's headers throughout, which is what this run
does and what makes its four stages internally consistent -- the 4.4 run had
used 4.3 headers for stage 1 and 4.4's for stages 2 through 4.  That include
difference, and nothing else, accounts for the 4-byte size gap against the 4.4
run at stages 2-4.

**Lite1 ships `cexp.c` pre-generated**, so reproducing GNU cpp there does not
need the Berkeley-yacc detour described above.

The linked stage-1 binaries are the same size (923525) but not identical,
because the two links were given their objects in different orders; text, data
and bss are equal to the byte and the two compilers produce identical output on
the same input.
