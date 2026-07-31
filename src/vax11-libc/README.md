# vax11-libc

A small K&R C library for VAX UNIX, built by the cross toolchain in `../../bin`
and meant to host native VAX tools (the target release's own `as`, `cpp`,
`pcc`, `ld`, and ultimately gcc's `cc1`) under `vax11-apsim`.

See [`../../docs/libc-universe-design.md`](../../docs/libc-universe-design.md)
for the design and [`docs/user-guide.md`](docs/user-guide.md) for building and
linking.  The short version: **there is ONE library.**  The universe is
chosen when a program is LINKED -- `vax11-ld --universe=NAME` stamps an absolute
`__univ` into the executable -- and the few routines whose ABI moved between
releases read that flag and dispatch at run time.  So the same `libc.a` serves
every personality; the source is split only where the kernel boundary is:

```
common/          The whole library -- one build serves every era.
  gen/           ABI-independent C: string, ctype, malloc, qsort.
  stdio/         the stdio core.
  sys/           the kernel boundary: the hand-written stubs (cerror, sbrk, the
                 dup/dup2 and getuid/geteuid pairs) and the routines whose ABI
                 moved (setjmp/longjmp, fork) as one function dispatching on
                 __univ.  The ~27 pure `chmk' stubs are NOT here -- they are
                 generated from the numbers table (see below).
  csu/           crt0/mcrt0 -- copy the __univ flag ld stamps into a C cell.
include/         the matched header set (a libc and its headers are one unit)
build/           products: libc.a, crt0.o, and stubs/ (generated; git-ignored)
```

## Universes

The library builds once; a universe is selected at link and matched to an apsim
kernel at run:

```sh
make                         # -> build/{libc.a,crt0.o}  (universal)
make check                   # link hosted-C programs --universe=32v, apsim v7
make check-all               # the SAME libc.a under EVERY universe apsim hosts
```

- **32v** -- the VAX port of V7 -- the sources are 32V's own `libc`, this pcc's
  native K&R dialect; apsim personality `v7`.
- **3bsd** -- 3BSD kept 32V's kernel interface, so no syscall NUMBER differs from
  32V; only `fork`'s child/parent test was rewritten (and 3BSD adds
  `vfork`/`mpxcall`/`vread`/`vwrite`).  `fork` dispatches on `__univ`.
- **4.2bsd / 4.3bsd** -- the big renumbering.  Calls move: `stat` 18→38 and
  `fstat` 28→62 (pure stubs, so their dispatch is *generated* from the table),
  `wait` 7→84 (hand-written, only the number dispatches), and `signal`, which at
  4.2 stops being the V7 trap and becomes a wrapper over `sigvec` (108).  `sbrk`
  does **not** move -- the library has always reached the break through syscall
  17, and 4.3's own `sbrk.s` still does.
- **Net/2, Reno, 4.4, Ultrix, the Research editions, NetBSD, OpenBSD** -- the
  same `libc.a` serves them too, because the moved-call dispatch is on `__univ`
  *ranges*, not the eight generation points.  `signal` is the clearest case:
  Net/2 renumbered `signal(48)` into `sigprocmask`, so the V7 trap fails there --
  but wrapping `sigvec(108)` (which every 4.x kept) is both faithful and
  universal, and needs no way to tell Reno from plain 4.3.

`make check-all` proves the ONE `libc.a` HOSTS C under **every universe apsim
can host** -- System III/V, 32V through 4.4, the Research editions, NetBSD and
OpenBSD: stdio (`printf` through `doprnt`), `malloc`, the syscall ABI
(`open`/`read`/`write`/…), `stat`, `fork`/`wait`, `setjmp`/`longjmp`, and a
`SIGFPE` handler all run under each personality.  32V's own `cpp` and native
compiler have also been built against this libc and run under apsim.

One fidelity note remains: the **`stat` struct layout** moved with its number,
and the tests check that the dispatched call reaches a working syscall, not that
the header's `struct stat` matches every era byte for byte -- apsim's shaped
syscall handlers marshal the struct on the kernel side.  That is header/marshal
work, not number work.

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

## Generated stubs

A pure syscall stub is nothing but `chmk` and an error check; the only thing
that varies between releases is the number.  So they are not kept as files --
`tools/mkstubs.py` generates them from
[`numbers.tsv`](../vax11-apsim/docs/syscalls/numbers.tsv) for the `UNIVERSES`
the library serves, into `build/stubs`.  A call whose number is the same across
that set becomes a plain stub; one whose number *moved* (`stat` 18→38 at 4.2,
`fstat` 28→62, `wait` in its hand-written form) becomes a single stub that
dispatches on `__univ`.  Each generated stub was checked to disassemble
identically to the hand-written one it replaced.  **Adding a universe is adding
its column to the table** -- the numbers, and any mover's dispatch, fall out.

## Build notes

The tools are the cross toolchain, not the host `cc`.  A `.s` goes straight to
`vax11-as` -- which reads `#` as a comment -- and only falls back to `cpp` for
the files that use cpp macros (`doprnt.s` names its registers with `#define`,
the way 32V's own build does).  Plain syscall stubs are never preprocessed;
their `#` comments sit in column 1, where cpp would reject them.
