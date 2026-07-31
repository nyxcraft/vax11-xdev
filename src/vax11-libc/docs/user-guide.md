# vax11-libc — user guide

`vax11-libc` is one K&R C library for VAX UNIX, built by the cross toolchain and
run under `vax11-apsim`. **One build serves every era**; the era is chosen when a
program is linked. For why it works that way, see the
[design document](../../../docs/libc-universe-design.md).

---

## 1. Build

```sh
make                 # -> build/libc.a and build/crt0.o  (universal)
```

Both products are era-independent. The build uses the cross tools in `../../bin`
(`vax11-cpp`, `vax11-pcc`, `vax11-as`, `vax11-ar`, `vax11-ranlib`), not the host
`cc` — it produces VAX objects. The pure syscall stubs are generated into
`build/stubs/` from the shared numbers table; everything else compiles from
`common/`.

---

## 2. Link a program against it

Pick the era at link time with `vax11-ld --universe=NAME`; the order is
`crt0.o`, your objects, then `libc.a`:

```sh
vax11-cpp -Iinclude -Dvax prog.c | vax11-pcc | vax11-as -o prog.o
vax11-ld --universe=bsd43 -o prog build/crt0.o prog.o build/libc.a
vax11-apsim --universe=bsd43 ./prog          # or VAX11_UNIVERSE=bsd43 vax11-apsim ./prog
```

The **same** `libc.a` and `crt0.o` are used for every universe — only the
`--universe` on the link (and the matching apsim personality) changes. `vax11-ld`
stamps the era id into the executable as `__univ`, and the few routines whose ABI
moved read it at run time.

Headers come from `include/` (`-Iinclude`); a libc and its headers are one unit,
so use these, not the host's.

---

## 3. Test

```sh
make check           # the suite under one universe (32v), apsim personality v7
make check-all       # the SAME libc.a under every universe apsim can host
```

`make check-all` is the proof that one build is universal: it links and runs
stdio, malloc, the raw syscall ABI, `stat`, `fork`/`wait`, `setjmp`/`longjmp`, a
`SIGFPE` handler and the `__univ` hand-off under each of ~23 personalities —
System III/V, 32V through 4.4, the Research editions, NetBSD and OpenBSD.

`sh tests/run.sh NAME` runs the suite under a single universe if you want to
focus on one.

---

## 4. What is where

```
common/gen/     ABI-independent C: string, ctype, malloc, qsort
common/stdio/   the stdio core
common/sys/     the kernel boundary: hand-written stubs and the __univ movers
                (fork, wait, setjmp/longjmp, signal, creat)
common/csu/     crt0/mcrt0 -- copy the __univ stamp into a C cell
include/        the matched header set
build/          products: libc.a, crt0.o, stubs/ (generated; git-ignored)
tools/mkstubs.py  generates the pure syscall stubs from numbers.tsv
```

Adding a universe is adding its column to the numbers table and a run to
`CHECKUNIV`; see the [design document](../../../docs/libc-universe-design.md).
