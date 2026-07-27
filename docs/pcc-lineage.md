# Which pcc, and what each one has

Three Portable C Compilers are on hand for the VAX, and the question that keeps
coming up is whether the AT&T line has anything the Berkeley one we ship does
not.  Measured rather than argued: all three were built and the same programs
fed through each.

    System III   ~/unix/sys3/usr/src/cmd/cc          (1980)
    System V R2  ~/unix/svr2/usr/src/cmd/cc/pcc      (1984)
    Berkeley     src/vax11-pcc                       (1990, CSRG final)

All three build with this repository's cross tools and run under vax11-apsim;
SVR2's is 16 objects and links to a 113407-byte compiler.  SVR2 ships c2 and
cpp beside it, as System III does.

## Language features

`ok` means it compiled clean, `warn` compiled with a diagnostic, `ERR` was
rejected.

    enum              sys3 ok     svr2 ok     berkeley ok
    enum arithmetic   sys3 ok     svr2 ok     berkeley ok
    struct assignment sys3 ok     svr2 ok     berkeley ok
    struct return     sys3 ok     svr2 ok     berkeley ok
    bitfields         sys3 ok     svr2 ok     berkeley ok
    unsigned char     sys3 ok     svr2 ok     berkeley ok
    void functions    sys3 ok     svr2 ok     berkeley ok
    asm statements    sys3 ok     svr2 ok     berkeley ok
    long identifiers  sys3 ok*    svr2 ok     berkeley ok    (* but see below)
    void *            sys3 ERR    svr2 ERR    berkeley ok
    const/volatile    sys3 ERR    svr2 ERR    berkeley ERR
    signed            sys3 ERR    svr2 ERR    berkeley ERR
    long double       sys3 ERR    svr2 ERR    berkeley ERR

So SVR2 adds no language feature over System III, and the only one Berkeley has
that neither AT&T compiler does is `void *`.  None of the three is ANSI: no
`const`, `volatile` or `signed`.

A correction on that table.  An earlier pass reported System III as lacking
`enum`, which was wrong: the harness treated any output on stderr as failure,
and what it saw was the warning "enumeration type clash, operator RETURN" from
a perfectly accepted program.  Exit status is the thing to test; a compiler
that warns is not a compiler that refused.

## What SVR2 actually adds: FLEXNAMES

The real difference does not show up as an accepted or rejected program.  It
shows up as two different variables becoming one.

Given two 40-character identifiers differing only in the last character:

    System III   emits  _aaaaaaa                     for BOTH
    SVR2         emits  _aaaa...a1  and  _aaaa...a2
    Berkeley     emits  _aaaa...a1  and  _aaaa...a2

System III's pcc truncates to eight characters and silently merges names that
differ past that.  It compiles, links and runs; it is simply the wrong program.
`FLEXNAMES` does not appear anywhere in its source.  SVR2's `pcc.mk` builds
with `-DFLEXNAMES` and `scan.c` is conditional on it.

That is worth knowing when building period source with a period compiler, and
it is the one place where "which pcc" changes an answer rather than a
diagnostic.

## The other addition: messages.c

SVR2 moves its diagnostics into `mip/messages.c`, 278 lines holding 259 format
strings in an indexed table, where System III has them inline at each call
site.  A packaging change -- it makes the strings replaceable without touching
the compiler -- not a behavioural one.

Accounting for the rest of the size difference: `trees.c` 1477 -> 1666 lines,
`pftn.c` 1822 -> 1967, `scan.c` 1013 -> 1162, and `reader.c` slightly smaller
at 1323 -> 1306.

## Nothing to adopt

Our pcc already has `FLEXNAMES` -- `#define FLEXNAMES 1` in `mip/config.h`,
"arbitrary length identifiers" -- and it accepts `void *`, which neither AT&T
compiler does.  On every probe above it is at least as capable as SVR2's, so
there is no feature here to take.

Where the AT&T line was ahead was `c2`, and that has been dealt with
separately: see `src/vax11-c2`, which is the Quasijarus continuation of the
Berkeley line rather than either AT&T one.
