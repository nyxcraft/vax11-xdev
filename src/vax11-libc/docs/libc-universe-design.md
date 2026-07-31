# vax11-libc — the universe design

This is the design document `common/sys/fork.s` and `setjmp.s` point to. It
explains the one thing that makes `vax11-libc` unusual: **there is one library**,
and it serves every VAX UNIX era from a single build. For how to *use* it, see
the [user guide](user-guide.md).

---

## 1. One library, the era chosen at link

A **universe** is a VAX UNIX era (see the [cc design](../../vax11-cc/docs/design.md)).
The obvious way to support many eras is a libc per era. `vax11-libc` does not:
there is one `libc.a`, and the era is selected when a program is **linked** —
`vax11-ld --universe=NAME` stamps an absolute symbol `__univ` equal to that era's
id into the executable. The few library routines whose kernel ABI moved between
releases read that stamp and dispatch at **run time**. So the same `libc.a`
hosts a 32V program and an OpenBSD program; only the link differs.

`crt0` copies the stamped `__univ` into a C-addressable cell (`___univ`) before
`main`, and the movers branch on it: `cmpl ___univ,$N` / `bgeq …`. The
`univ` test asserts exactly this hand-off — it reads what `vax11-ld` stamped out
of the linked binary with `nm` and checks the running program sees the same
value, for every universe, with no table of ids to maintain.

---

## 2. Three kinds of code

The source is split only where the kernel boundary is:

- **ABI-independent C** (`common/gen`, `common/stdio`) — string, ctype, malloc,
  qsort, the stdio core. Identical for every era; the VAX C ABI does not move.
- **Pure syscall stubs** (generated) — a stub that is nothing but `chmk $n` and
  an error check. The only thing that varies is the number `n`, so these are not
  kept as files: `tools/mkstubs.py` emits them from the shared
  [`numbers.tsv`](../../vax11-apsim/docs/syscalls/numbers.tsv). A call whose
  number is constant becomes a plain stub; one whose number **moved** (e.g.
  `stat` 18→38 at 4.2, `fstat` 28→62) becomes a single stub that dispatches on
  `__univ`.
- **Hand-written movers** (`common/sys/*.s`) — the calls whose *code*, not just
  number, moved: `fork`, `wait`, `setjmp`/`longjmp`, `signal`, `creat`. Each is
  one function that keeps every era's behavior and selects on `__univ`. It does
  not pick one era and "fix" the others — where an era shipped a bug, the library
  reproduces it under that universe (see `longjmp`, below).

---

## 3. Generation points vs. dispatch ranges

`mkstubs` generates for a **set** of universes (the `UNIVERSES` in the Makefile:
`32v 3bsd bsd42 bsd43 openbsd netbsdaout netbsd15elf netbsd`). That set is not the
list of universes the library serves — it is the list of **distinct numbering
points**. The dispatch a mover (or a generated mover) emits is on `__univ`
*ranges* (`>= 42`, `< 201`, …), and a range covers every era between its
endpoints. So one build serves the whole continuum, and `make check-all` runs the
suite under **every** universe apsim can host — System III/V, 32V through 4.4, the
Research editions, NetBSD and OpenBSD (23 of them) — not just the eight it
generated from.

This is why adding a universe is usually free: if its numbers fall inside ranges
that already exist, nothing changes. It costs a generation point only when it
introduces a *new* distinct number for some call.

---

## 4. The movers, one by one

- **`fork`** — the child/parent are distinguished by different means across the
  lineage; 32V/V7 (`__univ < 30`) tests `r1` before the carry, 3BSD onward checks
  the carry then `jlbc`. Same syscall, different post-trap test.
- **`wait`** — number 7 before 4.2 (`__univ < 42`), 84 from 4.2 on. The status
  decoding is identical; only the number dispatches.
- **`setjmp`/`longjmp`** — the worked example of *faithful* divergence. 32V/V7
  shipped `longjmp` reading its value argument *after* restoring `ap`, so it
  returned garbage; 3BSD moved the read earlier. `setjmp.s` carries both, and
  under `--universe=32v` `longjmp` is still broken — on purpose. The suite asserts
  it: 3BSD+ delivers the passed value, V7 does not.
- **`signal`** — the worked example of a *number* that moved in a way a shared
  `__univ` id could have made impossible, but does not:
  - `__univ >= 210` → NetBSD `__sigaction_sigtramp(340)`, 24-byte struct;
  - `__univ` 201–202 → OpenBSD `sigaction(46)`, 12-byte struct;
  - `__univ >= 42` → **`sigvec(108)`** — what real 4.2BSD `signal()` actually
    wrapped (reliable signals, not the V7 one-shot);
  - `__univ < 42` → the classic `signal(2)` trap (48); `sigvec` did not exist
    before 4.2.

  The subtlety: **Net/2 renumbered `signal(48)` into `sigprocmask`**, so the old
  V7 trap returns `EINVAL` on Net/2, Reno and 4.4 — but every 4.x release kept
  `sigvec(108)`. Wrapping `sigvec` is therefore both the faithful call and the one
  that works across the whole lineage. It also sidesteps a real limit of the
  `__univ` scheme: Reno and plain 4.3 share the id 43 (their difference is an
  apsim *flag*, not the era id), so the library **cannot** tell them apart — and
  does not need to, because both want `sigvec`. When an ABI split lands inside a
  single `__univ` id, the way out is a call that is uniform across that id.
- **`creat`** — OpenBSD (`__univ` 201–202) dropped the `creat(2)` syscall, so the
  wrapper issues `open(path, O_WRONLY|O_CREAT|O_TRUNC, mode)`; every other era —
  the BSD lineage and NetBSD (≥210), which kept `creat` at 8 — uses the real trap.

---

## 5. Division of labor with apsim

The library owns the **number** and the **calling convention**; `vax11-apsim`
owns the **struct shapes**. `stat` is the example: the number moved (18→38) and
the library dispatches it, but the `struct stat` *layout* also moved, and apsim's
shaped syscall handlers marshal that on the kernel side. So the `stat` test checks
that the dispatched call reaches a working syscall on each kernel, not that the
header's struct matches every era byte for byte — that marshalling is apsim's.

---

## 6. Testing

`tests/run.sh NAME` links a handful of small C programs against the built
`libc.a` + `crt0.o` with `--universe=NAME` and runs each under the matching apsim
personality, checking the answer — stdio + malloc + strings, the raw syscall ABI,
`stat`, `fork`/`wait`, `setjmp`/`longjmp`, a `SIGFPE` handler, buffered streams,
and the `__univ` hand-off. `make check-all` runs that whole suite under every
universe in `CHECKUNIV` (the full span). The point is never one function in
isolation: it is that the library **hosts C** on a real program under each
personality — and that the movers are faithful, including where an era's behavior
was a bug.

---

## 7. For a maintainer

- **Add a universe by adding its column to the table**, and a run to `CHECKUNIV`.
  Its numbers — and any mover's dispatch — fall out of the ranges; you add a
  generation point only for a genuinely new number.
- **Keep the movers faithful.** A universe's authentic behavior, bug included, is
  the target; do not "fix" 32V's `longjmp`.
- **A shared `__univ` id cannot carry an ABI split.** Reno and 4.3 are both 43;
  when their ABIs diverge, resolve it with a call that is uniform across the id
  (as `signal` does with `sigvec`), not by trying to branch on an id that cannot
  distinguish them.
- **The library owns numbers; apsim owns struct shapes.** Do not marshal a moved
  struct layout in the stub.
