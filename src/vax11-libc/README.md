# vax11-libc

A small K&R C library for VAX UNIX, built by the cross toolchain in `../../bin`
and meant to host native VAX tools (the target release's own `as`, `cpp`,
`pcc`, `ld`, and ultimately gcc's `cc1`) under `vax11-apsim`.

See [`../../docs/libc-universe-design.md`](../../docs/libc-universe-design.md)
for the design.  The short version: **the kernel ABI is selected at link time,
not probed at run time.**  One source tree serves several UNIX personalities by
splitting the code where the kernel boundary is:

```
common/          ABI-independent C -- string, ctype, malloc, qsort, the
  gen/           stdio core.  Shared by every universe.
  stdio/
abi/
  32v/           the kernel boundary for one universe: syscall stubs, cerror,
    sys/         sbrk, setjmp.  This is the part that changes per personality
    csu/         and the part universe work modifies.
include/         the matched header set (a libc and its headers are one unit)
build/<univ>/    products: libc.a + crt0.o (git-ignored)
```

## The 32V universe

The first universe is **32V** -- the VAX port of V7 -- vendored from 32V's own
`libc` because it is exactly this pcc's native K&R dialect: all 91 C files
compile and all the assembly assembles, unmodified.  Its apsim personality is
`v7` (same kernel interface).

```sh
make                 # builds build/32v/{libc.a,crt0.o}
make check           # links hosted-C programs and runs them under apsim v7
```

`make check` proves the library HOSTS C: stdio (`printf` through 32V's
`doprnt`), `malloc`, the syscall ABI (`open`/`read`/`write`/…), and
`setjmp`/`longjmp` all work on real programs.  32V's own `cpp` has also been
built against this libc and run under apsim.

## Vendored, so it can be modified

The sources are vendored rather than built in place because universe support
means changing the ABI edge -- syscall numbers, `open` flags, `stat` layout,
the `signal`/`sigvec`/`sigaction` split.  One fix is already in: 32V's shipped
`longjmp` read its value argument after restoring `ap`, so it returned garbage;
`abi/32v/sys/setjmp.s` carries 3BSD's correction.

## Build notes

The tools are the cross toolchain, not the host `cc`.  A `.s` goes straight to
`vax11-as` -- which reads `#` as a comment -- and only falls back to `cpp` for
the files that use cpp macros (`doprnt.s` names its registers with `#define`,
the way 32V's own build does).  Plain syscall stubs are never preprocessed;
their `#` comments sit in column 1, where cpp would reject them.
