# vax11-libc

A small K&R C library for VAX UNIX, built by the cross toolchain in `../../bin`
and meant to host native VAX tools (the target release's own `as`, `cpp`,
`pcc`, `ld`, and ultimately gcc's `cc1`) under `vax11-apsim`.

See [`../../docs/libc-universe-design.md`](../../docs/libc-universe-design.md)
for the design.  The short version: **the kernel ABI is selected at link time,
not probed at run time.**  One source tree serves several UNIX personalities by
splitting the code where the kernel boundary is:

```
common/          Universal library -- one build serves every era.
  gen/           ABI-independent C: string, ctype, malloc, qsort.
  stdio/         the stdio core.
  sys/           calls whose ABI MOVED between eras, kept as one routine that
                 dispatches on __univ at run time (setjmp/longjmp so far).
  csu/           crt0 -- copies the __univ flag ld stamps into a C-readable cell.
abi/
  32v/           the still-per-universe kernel edge: the syscall-number stubs
    sys/         and cerror.  Being collapsed into table-generated stubs.
include/         the matched header set (a libc and its headers are one unit)
build/<univ>/    products: libc.a + crt0.o (git-ignored)
```

## Universes

Each universe is one `abi/<name>` plus the shared `common/`, selected with
`UNIV=`:

```sh
make            UNIV=32v      # -> build/32v/{libc.a,crt0.o}
make check      UNIV=32v      # link hosted-C programs, run under apsim v7
make check      UNIV=3bsd     # same programs, apsim 3bsd, abi/3bsd
make check-all                # every universe in the UNIVERSES list
```

- **32v** -- the VAX port of V7 -- vendored from 32V's own `libc`; apsim
  personality `v7`.  It is exactly this pcc's native K&R dialect: all 91 C files
  compile and the assembly assembles unmodified.
- **3bsd** -- the same `common/`, only `abi/3bsd` swapped in (72 stubs incl.
  `vfork`, `mpxcall`); apsim personality `3bsd`.  3BSD kept 32V's kernel
  interface, so the shared C library carries over untouched -- which is the
  whole point of the split.

`make check` proves each library HOSTS C: stdio (`printf` through `doprnt`),
`malloc`, the syscall ABI (`open`/`read`/`write`/…), `setjmp`/`longjmp`, and a
`SIGFPE` handler all work on real programs, under that universe's personality.
32V's own `cpp` and native compiler have also been built against the 32v libc
and run under apsim.

## Vendored, so it can be modified

The sources are vendored rather than built in place because universe support
means owning the ABI edge -- syscall numbers, `open` flags, `stat` layout, the
`signal`/`sigvec`/`sigaction` split.  Where a call's behavior moved between
releases the library keeps EVERY era's actual code and dispatches on `__univ`
at run time; it does not pick one and "fix" the others.  The worked example is
`longjmp`: 32V/V7 shipped it reading the value argument after restoring `ap`, so
it returned garbage, and 3BSD moved the read earlier.  `common/sys/setjmp.s`
carries both, and under `--universe=32v` `longjmp` is still broken -- faithfully
(the suite asserts it: 32V delivers garbage, 3BSD delivers the value).

## Build notes

The tools are the cross toolchain, not the host `cc`.  A `.s` goes straight to
`vax11-as` -- which reads `#` as a comment -- and only falls back to `cpp` for
the files that use cpp macros (`doprnt.s` names its registers with `#define`,
the way 32V's own build does).  Plain syscall stubs are never preprocessed;
their `#` comments sit in column 1, where cpp would reject them.
