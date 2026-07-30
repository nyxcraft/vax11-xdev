# 04 — The system-call layer

This document describes the code path that turns a guest `chmk` (change-mode-to-
kernel) instruction into a host Linux system call: the calling convention, the
recently-refactored coordinator and its ERESTART/restart policy, the multiple
kernel universes and the syscall-number collisions they resolve, argument
decoding and its safety bounds, the GIL discipline around blocking calls, the
`fcntl` file-status-flag translation, and the errno/structure translators. It
assumes you have read [00 — Overview](00-overview.md).

The layer is:

- `apsim_syscall.c` (~880 lines) — the `do_syscall` coordinator: the calling
  convention, the per-universe remap **tables** (§3), the ERESTART/restart
  policy, and the `switch (code)` skeleton whose ~320 `case` bodies are
  `#include`d from the topical fragments below.
- `apsim_sys_*.inc` (14 files, ~7500 lines total) — the case bodies of
  `do_syscall`'s switch, grouped by theme (`core`, `proc`, `ipc`, `socket`,
  `fmeta`, `vm`, `kqueue`, `openbsd`, `lwp`, `ultrix`, `bsdext`, `at`,
  `nbmodern`, `compat`). These are *not* standalone translation units: each is a
  contiguous run of `case` labels that shares `do_syscall`'s frame, spliced back
  into the one switch by the preprocessor (§2.2).
- `apsim_io.c` (~2380 lines) — the kernel-side data translators (`syscall_ret`,
  `errno_h2g`, `sysarg`, and the `stat`/`statfs`/`statvfs`/`sockaddr`/`termios`/
  IPC/`kinfo_proc` structure converters). The heavy structure work is documented
  in [08 — I/O and filesystem](08-io-filesystem.md); this document covers the
  entry points and the errno map.

Sibling subsystems reached from here have their own documents:
[05 — Signals](05-signals.md), [06 — LWP/GIL/threads](06-lwp-gil-threads.md),
[08 — I/O and filesystem](08-io-filesystem.md), [09 — ptrace](09-ptrace.md).

---

## 1. The calling convention

### 1.1 From `chmk` to `do_syscall`

The VAX syscall trap is the `chmk` instruction (opcode `0xbc`, `code.rw`). Its
implementation in the instruction loop is small (`apsim_core.c`, case `0xbc`):

```c
case 0xbc: {           /* chmk  code.rw */
        ChmkPC = opc_pc;
        do_syscall(ops[0].val, R[AP] + 4);
        break;
}
```

Two things are captured here and both matter downstream:

- **`ChmkPC = opc_pc`** records the address of the `chmk` instruction itself
  (the opcode PC, *before* the operand was consumed). This is the single anchor
  the restart machinery backs `R[PC]` up to when a blocking call must be
  re-issued transparently (§2.3).
- **`do_syscall(ops[0].val, R[AP] + 4)`** passes the call number as the `chmk`
  operand (`ops[0].val`) and an *argument base* of `R[AP] + 4`.

On the VAX, a `calls`/`callg` frame leaves `AP` (the argument pointer, R12)
pointing at the argument list, whose first longword is the argument *count*. The
kernel's `trap.c` skips that count word to reach the first argument; apsim does
the same by passing `R[AP] + 4` (`+ NBPW`, one longword). Hence the comment in
`do_syscall`:

```c
/* argbase points at ap+NBPW (first arg word), per kernel trap.c */
```

### 1.2 `sysarg` — reading an argument

Every case reads its arguments through one accessor (`apsim_io.c`):

```c
uint32_t sysarg(uint32_t argbase, int i) { return r32(argbase + 4 * i); }
```

so `sysarg(argbase, i)` is argument *i* (0-based) — a 32-bit guest longword read
straight from guest memory at `argbase + 4*i`. There is no host-side argument
marshalling; a case pulls exactly the words it needs. 64-bit guest values
(a NetBSD `off_t`, say) occupy two argument slots and are reassembled by hand;
`pread` (case 173) is representative:

```c
off = (off_t)(((uint64_t)sysarg(argbase, 5) << 32) | sysarg(argbase, 4));
```

Note the `pad` slot: NetBSD's off_t syscalls carry a padding longword so the
64-bit value lands on an even register pair, which is why `pread`'s offset is in
args 4/5, not 3/4 (arg 3 is the pad).

### 1.3 The indirect syscall (`chmk $0`)

The classic BSD `indir`/`syscall(2)` mechanism is `chmk $0` with the real call
number in the first argument slot. The coordinator unwraps it first:

```c
if (code == 0) {
        code = r32(argbase);   /* real number is arg 0 */
        argbase += 4;          /* shift the arg base past it */
}
```

After the shift, `sysarg(argbase, 0)` is the *indirected* call's first argument,
so every downstream case is oblivious to whether it was reached directly or
indirectly.

### 1.4 The return contract — `syscall_ret`

The VAX/4BSD kernel returns a syscall result in `R0` (and `R1` for the second
return value), signalling failure with the PSL carry (C) bit: libc's syscall
stubs branch on `bcs`/`bcc` and, on carry, move `R0` into `errno` and return
−1. apsim reproduces this exactly (`apsim_io.c`):

```c
void syscall_ret(uint32_t v1, uint32_t v2, int err)
{
        if (err) {
                CC_C = 1;                       /* carry set => error */
                R[0] = (uint32_t)errno_h2g(err);/* guest errno in R0  */
        } else {
                CC_C = 0;                       /* carry clear => ok  */
                R[0] = v1;                      /* primary return     */
                R[1] = v2;                      /* secondary return   */
        }
}
```

So the whole contract is: **on error, C=1 and R0 = the guest (BSD) errno; on
success, C=0, R0 = rv, R1 = rv2.** The host errno is mapped to the guest's
numbering by `errno_h2g` on the way out (§6.1) — a case never writes a raw Linux
errno into `R0`.

`R1`/rv2 is used by the handful of calls that return two values: `getuid`/
`getgid` (real in R0, effective in R1), `pipe` (readfd/writefd), `fork` (pid in
R0, a parent/child selector in R1), and `wait`/`wait3` (pid in R0, status in R1).

---

## 2. The coordinator

`do_syscall` was refactored so that the parts common to *every* syscall live in
three small helpers around one large `switch`. A case's job is narrow: decode
its arguments, do the host work, set the locals `rv`/`rv2` (the values bound for
R0/R1) and `e` (an errno, 0 on success), then `break`. Everything shared — the
entry/exit trace and, above all, the ERESTART decision — is owned by the
coordinator.

### 2.1 Entry trace

```c
static void syscall_trace_enter(uint32_t code)
{
        if (TraceSys)
                fprintf(stderr, "[L%d sys %u]", Cur ? Cur->lid : 0, code);
}
```

Under `-s` this prints `[Ln sys N]` naming the LWP (`Cur->lid`) and the resolved
call number, so a trace interleaves cleanly when several LWPs run.

### 2.2 The dispatch switch

`do_syscall` traces the entry, applies the active universe's remap table (§3),
then dispatches:

```c
void do_syscall(uint32_t code, uint32_t argbase)
{
        int  e = 0;
        long rv = 0, rv2 = 0;
        int  K44stat = 0, K44quad = 0;         /* shape flags a remap may set */

        if (code == 0) { code = r32(argbase); argbase += 4; }  /* indirect */
        ...
        syscall_trace_enter(code);
        if (Kv8)      code = sremap_apply(V8Remap, code, &K44stat, &K44quad);
        if (Kopenbsd) code = sremap_apply(OpenbsdRemap, code, ...);
        if (Knetbsd)  code = sremap_apply(KnetbsdRemap, code, ...);
        if (K44) ...  code = sremap_apply(K44Remap, code, ...);   /* §3 */

        switch (code) {
#include "apsim_sys_core.inc"     /* case 1 exit, 3 read, 4 write, ... */
#include "apsim_sys_proc.inc"     /* signals, fork/wait/exec, pipe     */
                ...                /* 12 more topical fragments         */
#include "apsim_sys_compat.inc"   /* B44/NBSYS compat cluster + tail   */
                default:
                        fprintf(stderr, "apsim: syscall %u unimplemented"
                                        " -> ENOSYS (pc=0x%08x)\n", code, R[PC]);
                        e = ENOSYS;      /* what a real kernel returns for an
                                          * unassigned number; a feature probe
                                          * reads it as "call absent" and falls
                                          * back, where EINVAL read as "bad args" */
                        break;
        }

        syscall_finish(code, rv, rv2, e);
}
```

The `switch` has ~320 top-level cases spanning all universes, their bodies
`#include`d from the 14 topical `apsim_sys_*.inc` fragments in order. This is a
**purely textual** split: the preprocessed translation unit is identical to the
former single 7k-line switch — `cc -E -P` output is byte-for-byte the same — so
every `break`/`return`/`goto`/`continue` still acts on `do_syscall`'s frame. A
handler is edited in the fragment for its theme, never in `apsim_syscall.c`.

The `default` faults the way a real kernel fails an unassigned number: it reports
`ENOSYS` and logs the number and PC. (`ENOSYS`, not the older `EINVAL`: a program
probing for a newer syscall must be able to tell "call absent, fall back to the
old interface" from "call present, rejected my arguments" — `EINVAL` conflates
the two.) Most cases fall through to the shared exit (`syscall_finish`); the
exceptions are the *context-replacing* calls (§2.5), which install their own
registers and `return` from `do_syscall` before ever reaching `finish`.

### 2.3 `syscall_finish` and the ERESTART model

`syscall_finish` owns the exit path:

```c
static void syscall_finish(uint32_t code, long rv, long rv2, int e)
{
        if (e == EINTR && syscall_should_restart(code)) {
                R[PC] = ChmkPC;                 /* back up to the chmk */
                if (TraceSys) fprintf(stderr, " -> restart\n");
                return;
        }

        syscall_ret((uint32_t)rv, (uint32_t)rv2, e);

        if (TraceSys) {
                if (e) fprintf(stderr, " -> err %d\n", e);
                else   fprintf(stderr, " -> %ld\n", rv);
        }
}
```

The ERESTART question is: a blocking host call returned `EINTR` — should the
guest see it, or should the call be transparently re-issued? This is the exact
problem the BSD kernel solved with its `ERESTART` pseudo-error, and the code's
own comment records the rationale verbatim:

> A blocking call came back EINTR. The guest may only see that error if a
> handler installed with interrupt semantics is about to run (or the call is a
> never-restart one). Otherwise — a handler with SA_RESTART (the 4.2 sigvec
> default), a job-control stop, an ignored signal, or a host signal with no
> guest mapping at all — the interruption must be invisible, so the call is
> re-issued.

The decision is `syscall_should_restart`:

```c
static int syscall_should_restart(uint32_t code)
{
        int s, handler = 0, interrupts = 0;
        int never = syscall_never_restarts(code);

        for (s = 1; s < 32; s++) {
                if ((!Pending[s] && !Cur->tpending[s]) || (Gsigmask & sigbit(s)))
                        continue;                       /* not deliverable now */

                if (Gsig[s] > 1) {                      /* a real handler      */
                        handler = 1;
                        if (!(Gsig_flags[s] & 2))       /* no SA_RESTART       */
                                interrupts = 1;
                }
        }

        return !handler || !(never || interrupts);
}
```

Walk it carefully. For each signal 1..31 that is **pending** (process-wide
`Pending[s]` *or* thread-directed `Cur->tpending[s]`, the latter set by
`_lwp_kill`; see [06](06-lwp-gil-threads.md)) and **not blocked** by the guest
mask `Gsigmask`:

- If it has a real guest handler (`Gsig[s] > 1` — values 0 and 1 are SIG_DFL and
  SIG_IGN), set `handler`.
- `Gsig_flags` uses NetBSD's `sa_flags` encoding, in which **bit 2 is
  SA_RESTART** (`apsim_signal.c`: "SA_RESTART=2 SA_RESETHAND=4 SA_NODEFER=0x10").
  `sigvec`'s `SV_INTERRUPT` is the inverse of that bit — case 108 stores
  `Gsig_flags[sig] = (svf & SV_INTERRUPT) ? 0 : 2`, so the *4.2 default of no
  SV_INTERRUPT becomes SA_RESTART*. Hence `!(Gsig_flags[s] & 2)` means "this
  handler interrupts" and sets `interrupts`.

The return value `!handler || !(never || interrupts)` decodes to:

| situation | restart? |
|---|---|
| no deliverable handler at all — a job-control stop, an ignored signal, or a host signal with no guest mapping | **restart** (return 1) |
| handler present, SA_RESTART, and a restartable call | **restart** (return 1) |
| handler present but interrupt semantics (no SA_RESTART) | deliver EINTR (return 0) |
| handler present and the call is a never-restart one (§2.4), regardless of SA_RESTART | deliver EINTR (return 0) |

When it returns 1, `syscall_finish` sets `R[PC] = ChmkPC` and returns without
touching R0/R1/carry — the instruction loop then re-executes the `chmk`. The
registers a re-issue depends on (for `wait3`, R0/R1 and the four condition-code
bits that select `wait3` vs `wait`) are saved and restored across any handler
run, so the re-issued call sees identical inputs; `should_restart` deliberately
touches none of them.

The "no handler ⇒ restart" branch is what makes `pause` behave: a job-control
stop signal with default action `stop` has no handler, so `pause` restarts,
re-enters the wait, and the process stops rather than waking — exactly POSIX's
"stops do not wake it."

### 2.4 The never-restart calls

Some calls must *never* be transparently restarted: even under SA_RESTART, an
interrupting signal has to surface as `EINTR` so the caller can re-evaluate its
own timeout or condition. They are named in one place
(`syscall_never_restarts`) rather than scattered as bare numbers:

| number(s) | call | why it must not restart |
|---:|---|---|
| 93, 417 | `select` / `__select50` | the caller owns the timeout; a restart would silently extend or lose it. rogue's `nap()` and vi's escape-timeout engine both depend on this |
| 209 | `poll` | same timeout ownership as select |
| 29 | `pause` | must return so the caught handler's effect is observed |
| 111 | `sigpause` | the pre-suspend mask is restored by the woken handler's return, so the call must unwind to it |
| 294 | `__sigsuspend14` | same as sigpause, with a full `sigset_t` |
| 435, 501 | `__kevent50` / `__kevent100` | the caller re-checks the changelist/deadline after each wake; a lost wake edge would hang `tail -f` |

`syscall_never_restarts` is consulted only when a *handler* is present — its
result feeds the `never || interrupts` term. Without a deliverable handler the
first branch (`!handler`) already restarts, which is correct even for these
calls (an ignored signal or a stop should not wake them).

Note that `pause`, `sigpause`, and `__sigsuspend14` set `e = EINTR`
*unconditionally* after their wait and rely entirely on this filter to decide
what the guest sees; `select`/`poll`/`kevent` set `e = errno` (which is `EINTR`
when the host call was interrupted). Either way the one filter arbitrates.

### 2.5 Context-replacing calls bypass `finish`

A call that installs a whole new register context must not have `syscall_ret`
overwrite R0/carry afterward, so it `return`s from `do_syscall` directly:

| case | call | how it returns |
|---|---|---|
| 1 | `exit` | calls host `exit()` — never returns |
| 11, 59 | `exec`/`execve` | on success `return` (new image installed by `do_execve`); on failure `break` to `finish` with the errno |
| 2, 66, 282 | `fork`/`vfork`/`__vfork14` | sets R0/R1/CC_C for parent and child, then `return`; on `fork()<0` calls `syscall_ret(0,0,errno)` and `return` |
| 7, 84, 449 | `wait`/`wait3`/`__wait450` | on a real reap, sets R0/R1/CC_C and `return`; on `EINTR`/`ECHILD` sets `e` and `break`s to `finish` (so wait *does* restart through the normal filter) |
| 42 | `pipe` | sets R0=readfd, R1=writefd, CC_C=0, `return` |
| 103, 139 | `sigreturn` | `do_sigreturn(scp)` replaces the context, then `return` |
| 308 | `setcontext` | rebuilds R[], mask, and on-stack flag from the guest `ucontext`, then `return` |

`getcontext` (307) is *not* in this list: it merely writes the current context
out to guest memory (storing `r0=0` so a later resume re-returns as success) and
falls through `finish` normally. `wait` is the subtle one — it returns directly
on the common path but deliberately routes its `EINTR` back through `finish`, so
a `wait` interrupted by an SA_RESTART signal restarts like any blocking call.

### 2.6 Control-flow sketch

```
chmk (apsim_core.c 0xbc)
  ChmkPC <- opcode PC
  do_syscall(code = chmk operand, argbase = AP+4)
        |
        v
  do_syscall:
    if code==0: code <- arg0; argbase += 4          (indirect syscall)
    syscall_trace_enter(code)                         ("[Ln sys N]")
    switch (code):
        case ...:                                     one case per number
            decode args via sysarg()
            resolve universe (Knetbsd/Ksys3/Ksvr2/Kern)   [§3]
            clamp guest lengths to GIOMAX                     [§4]
            gil_block_enter()  ---.  (only if the call can block) [§4.4]
            rv = host_syscall(...) |
            if (rv<0) e = errno    |  capture errno immediately
            gil_block_leave()  ---'
            translate structures / errno                      [§6]
            set rv/rv2/e; break
        context-replacing case: install regs; return          [§2.5]
    syscall_finish(code, rv, rv2, e):
        if e==EINTR && should_restart(code):
            R[PC] <- ChmkPC ; return                          (restart)
        syscall_ret(rv, rv2, e)                                (commit R0/R1/C)
```

---

## 3. Kernel universes

The same syscall *number* means different things in different guest operating
systems. apsim runs one binary at a time under one universe, selected at
startup and refined at image load, and the affected cases branch on the
universe flags.

### 3.1 Selecting the universe

The universes are defined once, in `../common/universes.tsv` — the single source
of truth shared by `vax11-ld` (which stamps a universe's id as `__univ` in the
binary), `vax11-apsim`, `vax11-as`, and `vax11-libc`. `make -C ../common`
generates `universe.h` from it; `apsim.c` projects that table to a name → (`Kern`
era, personality flag) map and resolves `VAX11_UNIVERSE` through it, accepting
either a canonical name or a historical alias (`4.2bsd`, `reno`, `netbsd10`, …).
An unrecognized value falls back to lenient substring matching.

The universes and the flag each sets:

| `VAX11_UNIVERSE` | flag → apsim global | meaning |
|---|---|---|
| unset / `auto` | `KernAuto` | auto-detect per image at load |
| `32v` (`v7`), `3bsd`, `bsd40/41/41c` | `Kern` = 7/30/41 | pre-4.2 BSD lineage (32V numbering, 16-byte dirent) |
| `v8` / `v9` / `v10` | `Kv8` | Research UNIX 8th–10th Ed (Bell, 4.1-lineage + a few moved calls) |
| `bsd42`, `ultrix` | `Kern` = 42 (`Kultrix`) | 4.2BSD; Ultrix-32 = 4.2 + DEC's own additions |
| `bsd43`, `bsd43tahoe`, `net1` | `Kern` = 43 | 4.3BSD and its Tahoe/Net-1 variants |
| `net2`, `bsd43reno` | `Knet2` | 4.3-Reno/Net-2: the 4.4 socket move without the 188-204 stat move |
| `bsd44`, `bsd44lite1`, `bsd44lite2` | `K44` (`K44lite2`) | 4.4BSD: sockets down into 27-32, stat/lseek up into 188-204 |
| `netbsdaout` / `netbsd15elf` / `netbsd` | `Knetbsd` | NetBSD/VAX 1.2 / 1.6-5.x / 6-10 (one flag; era decoded by syscall *number*) |
| `openbsd` / `openbsdelf` | `Kopenbsd` | OpenBSD/VAX 2.7-5.4 (32-bit time_t) |
| `openbsd64` | `Kopenbsd` + `Kobsd64` | OpenBSD/VAX 5.5-5.8 (64-bit time_t/ino_t: wider stat/timeval) |
| `svr2` / `sysv` | `Ksys3` + `Ksvr2` | System V R2 = System III core + SysV IPC |
| `sys3` | `Ksys3` | System III (AT&T/USG) |

`Kern` (declared `int Kern = 41` in `apsim_io.c`) names the BSD era for the
pre-4.4 line; from 4.4 on, a dedicated flag (`Knet2`/`K44`/`Knetbsd`/`Kopenbsd`)
governs. The one ABI default `Kern` still selects that is not disambiguated by
syscall number is the on-disk **directory format**: `Dir42 = (Kern >= 42)` (the
V7/4.1 16-byte record vs the 4.2 `struct direct`), and `Dir44` the 4.4 `d_type`
split — both forced on for the k44/net2/netbsd/openbsd universes; see
[08](08-io-filesystem.md).

> **On the name `v7`.** There was no 7th Edition Unix for the VAX: V7 (1979) is
> a PDP-11 system, and its VAX port was **UNIX/32V**, from which 3BSD in turn
> derived. So `v7`/`32v` names an *ABI lineage* — the pre-4.2 syscall numbering
> and the 16-byte directory record — and not a population of binaries, which on
> this architecture came from 32V.

The loader (`apsim_load.c`) refines an `auto` selection per image:

- an **ELF** image is NetBSD unless `Kopenbsd` was requested: `if (!Kopenbsd)
  Knetbsd = 1` (both NetBSD/VAX and OpenBSD/VAX are EM_VAX; only the syscall ABI
  and start protocol differ, so a forced OpenBSD universe keeps its identity).
- an **a.out** is BSD unless `VAX11_UNIVERSE=netbsd` forced it (`!ForceNetbsd`
  ⇒ `Knetbsd = 0`); NetBSD/OpenBSD a.out (1.2-1.5 / 2.7-5.3) is selected by name.
- under `auto`, `text_uses_42_syscall()` scans the text for 4.2-only numbers and
  sets `Kern = 42` or `41`.

So the dials a case can read are `Kern`, `Kv8`, `Knet2`, `K44` (+`K44lite2`),
`Knetbsd`, `Kopenbsd` (+`Kobsd64`), `Kultrix`, `Ksys3` (+`Ksvr2`). A convenience
predicate `Kvm = K44 || Knet2 || Knetbsd || Kopenbsd` names the universes that
carry the 4.4-era VM/quad suite (mmap/munmap/mprotect/madvise/`__sysctl`/quad
`lseek`), so a handler gates on it in one place instead of listing four flags.

### 3.2 The per-universe remap tables

Universes that renumber calls do **not** each scatter `if (Kxxx)` blocks through
the switch. Each such universe has one **data table** that maps its guest numbers
to apsim's canonical handler numbers, applied by a single pass before the switch:

```c
enum { SR_QUAD = 1, SR_STAT = 2 };            /* shape flags a remap can set */
struct sremap { uint16_t guest, canon, flags; };

static uint32_t sremap_apply(const struct sremap *t, uint32_t code,
                             int *stat44, int *quad) {
        for (; t->guest; t++)
                if (t->guest == code) {
                        if (t->flags & SR_STAT) *stat44 = 1;
                        if (t->flags & SR_QUAD) *quad = 1;
                        return t->canon;
                }
        return code;                          /* unlisted: number passes through */
}
```

The tables are `V8Remap`, `OpenbsdRemap`, `KnetbsdRemap`, `K44Remap`, and
`Knet2Remap` (the last two share a `K44_SHARED` macro; they diverge only on the
188-204 stat/lseek move that 4.4 has and Net/2 does not). `do_syscall` applies
the one for the active universe, so by the time the switch runs, `code` is always
canonical. Adding a universe is a table, not an edit to hundreds of cases, and a
listed call can no longer fall through to an *older*-era handler by accident — the
bug class that this refactor was built to kill.

Three points of discipline:

- **Number, not shape.** A remap entry moves a *number*; it never encodes a
  struct layout. Where a call's *shape* varies by era, the entry routes to a
  handler that bakes the layout in (see the shaped marshallers in
  [08](08-io-filesystem.md)), optionally setting `SR_STAT`/`SR_QUAD` so the
  canonical handler marshals the 96-byte stat or takes a quad length. A plain
  number-alias is used only when the shape is identical in every era.
- **Private canonical ranges.** When a universe has a call with *no* pre-existing
  canonical handler, the table routes it to a synthetic code in a private range,
  and the case is labelled with the same macro: `NBSYS(n) = 0x1000+n` (NetBSD),
  `B44(n) = 0x2000+n` (a 4.4 call the earlier lineage lacked), `OBSD(n) =
  0x3000+n` (an OpenBSD-shaped call). `NBSYS_COMPAT` (`= NBSYS(0)`) is the sink
  for NetBSD `compat_*` stubs apsim declines, resolving to `ENOSYS`.
- **One runtime pre-check.** The only condition a table can't express is 4.4BSD-
  Lite2's split of `shmsys` out of number 171, handled just before `K44Remap`
  is applied: `if (K44lite2 && code == 171) code = B44(171);`.

### 3.3 The number collisions

These are the concrete number reuses the tables and switch resolve. Empty cells
mean the number is unassigned in that universe and the case reports `ENOSYS`.

| number | BSD (`Kern`) | System III/V (`Ksys3`) | NetBSD (`Knetbsd`) | OpenBSD (`Kopenbsd`) | fragment |
|---:|---|---|---|---|---|
| 13 | `time` | `time` | **`fchdir`** | **`fchdir`** | core |
| 25 | — | — | **`geteuid`** | **`geteuid`** | nbmodern / (table→24) |
| 43 | `times` | `times` | **`getegid`** | **`getegid`** (table→47) | proc |
| 45 | — | **`lock`/`plock`** (SVR2) | — | — | ipc |
| 49/52/53 | — | **`msgsys`/`shmsys`/`semsys`** (SVR2) | — | — | ipc |
| 57 | `symlink` | **`utssys`** | `symlink` | `symlink` | fmeta |
| 62 | `fstat` (4.2 stat) | **`fcntl`** | — (uses 440) | **`getfsstat`** (table→OBSD) | ipc / openbsd |
| 63 | — | **`ulimit`** | — | **`statfs`** (table→OBSD) | ipc / openbsd |
| 64 | `getpagesize` | — | `getpagesize` | **`fstatfs`** (table→OBSD) | core / openbsd |
| 81/82 | `getpgrp(pid)`/`setpgrp` | — | **`getpgrp(void)`/`setpgid`** | same | proc |
| 193 | — | — | — (getsockopt2) | **`swapctl`** | openbsd |
| 240 | — | — | `nanosleep` (compat_50) | `nanosleep` | bsdext |
| 304 | — | — | — | **`__getcwd`** (table→296) | (→compat) |

The OpenBSD rows show why the renumbering needs the table: OpenBSD moved the whole
`statfs` family onto **62/63/64** (apsim's canonical `fstat`/`ulimit`/
`getpagesize`) and `__getcwd` to **304**, so without `OpenbsdRemap` sending them
to the right handlers, `df` issued `getfsstat(62)`, hit the `fstat` case, and got
`EBADF`. OpenBSD's own stat trio at 291/292/293 and `swapctl` at 193 are handled
the same way.

Beyond the collisions, NetBSD occupies a large block of **NetBSD-only numbers**
absent in the BSD/SysV eras: the `__*50` time-widened calls (`__gettimeofday50`
418, `__nanosleep50` 430, `__clock_gettime50` 427, `__stat50`/`__fstat50`/
`__lstat50` 439/440/441, `__wait450` 449), the `*at` family (457–471), the LWP
calls (`_lwp_create` 309 … `_lwp_ctl` 325, park/unpark 320/321/322/434/478),
64-bit `lseek` 199, `pread`/`pwrite` 173/174, `poll` 209, `kevent` 435/501,
`__getcwd` 296, `pipe2` 453, `statvfs`/`getvfsstat` 483–486, and the native
context/signal calls (`getcontext` 307, `setcontext` 308, `__sigaction_sigtramp`
340, `__sigprocmask14` 293, `__sigsuspend14` 294, `__sigaltstack14` 281). Each
guards with `if (!Knetbsd) { e = EINVAL; break; }` (or `ENOSYS`) at the top of
the case, so a guest from another era that stumbled onto the number gets the
historically-correct "unassigned" failure.

### 3.4 How a case consults the universe — worked examples

The pattern is a guard at the top of the case that switches meaning. The `time`
vs `fchdir` collision (case 13) shows why getting it wrong is not benign:

```c
case 13: {  /* time [V7..4.3] / fchdir [NetBSD] -- a genuine number collision:
             * fts(3) descends via fchdir and treats nonzero as failure, so
             * answering with time() here silently broke every fts consumer. */
        char *ep;
        if (Knetbsd) {
                if (fchdir(sysarg(argbase, 0)) < 0)
                        e = errno;
                break;
        }
        ep = getenv("APSIM_EPOCH");
        rv = ep ? (long)strtoul(ep, 0, 0)
                : (getenv("APSIM_DET") ? 1000000000 : time(0));
        break;
}
```

`times` vs `getegid` (case 43) branches the same way; the System III cases
branch on `Ksys3`. `utssys` (case 57) is the System III `uname`/`ustat`
multiplexor stealing BSD's `symlink` number:

```c
case 57:            /* symlink [BSD] / utssys [System III] */
        if (Ksys3) { /* type 0 = uname (36-byte utsname), type 2 = ustat */
                ...  /* synthesize a "sys3 3.0" utsname */
                break;
        }
        if (symlink(gstr(sysarg(argbase, 0)),
                    hostpath_nf(sysarg(argbase, 1))) < 0)
                e = errno;
        break;
```

and `fstat` vs `fcntl` (case 62) branches on `Ksys3`:

```c
case 62: {  /* fstat(fd,buf) [BSD] / fcntl(fd,cmd,arg) [System III] */
        struct stat st;
        if (Ksys3) {
                rv = fcntl(sysarg(argbase,0), sysarg(argbase,1), sysarg(argbase,2));
                if (rv < 0) e = errno;
                break;
        }
        if (fstat(sysarg(argbase, 0), &st) < 0) e = errno;
        else put_guest_stat42(sysarg(argbase, 1), &st);
        break;
}
```

The SysV IPC multiplexors (§7) all begin `if (!Ksvr2) { e = EINVAL; break; }`,
so those numbers stay unassigned outside the SVR2 universe.

---

## 4. Argument handling and safety

### 4.1 Reading arguments

Arguments come in through `sysarg` (§1.2). There is no bounds table describing
each syscall's argument shape; each case reads exactly the slots it uses, and
the values are untrusted 32-bit guest words. The safety obligations are
therefore per-case, and they cluster around two things: buffer *lengths* and
buffer *pointers*.

Pointers into guest memory are always dereferenced through the guest memory
accessors (`r32`/`w32`/`guest_read`/`guest_write`), never as host pointers, so a
wild guest address faults inside the page-table layer rather than corrupting the
host — see [01](01-guest-machine.md). This document is concerned with the
*length* side.

### 4.2 GIOMAX — the 16 MiB bound

A guest length is untrusted and 32-bit: a bogus or hostile value could ask the
host to `malloc` gigabytes or, worse, overflow a size computation. `GIOMAX`
is the ceiling on any single guest-driven host allocation:

```c
#define GIOMAX (16u * 1024 * 1024)   /* 16 MiB; comfortably covers real guest I/O */
```

Two enforcement patterns apply it, because "too big" means different things for
streaming versus structured buffers:

- **Streaming I/O — clamp to a short transfer.** For `read`/`write`/`recv*`/
  `send*` and the `iov_gather` accumulator, an over-large length is silently
  clamped to `GIOMAX`. A short `read`/`write` (fewer bytes than requested) is a
  normal, spec-compliant outcome, so truncating an extreme request never violates
  the ABI — it only bounds apsim's own allocation. `iov_gather` saturates its
  `total` at `GIOMAX` and additionally caps the vector count at `IOV_MAX` (1024).

- **Structured buffers — reject.** A `msgsnd` payload, a `semop`/`semctl` array,
  a `poll` set, a `pread`/`pwrite` buffer, or a file-backed `mmap` copy-in cannot
  be silently shortened without changing the operation's meaning, so these go
  through the checked allocators `gbuf(n)` / `gbuf_n(count, size)` (`apsim_io.c`),
  which **return `NULL`** for a size over `GIOMAX` or a `count*size` that would
  overflow. The caller turns that into `EINVAL`/`ENOMEM` for the guest rather
  than clamping. See the memory-safety discussion in [11](11-threat-model.md).

So the invariant is uniform — no single guest-driven allocation exceeds `GIOMAX`
— but the *response* to an over-large request is context-dependent: clamp where a
short transfer is legal, reject where it is not.

### 4.3 The read/write worked example

`write` (case 4) shows the full sequence — clamp, allocate, check, copy in, drop
the GIL, call, capture errno, reacquire, free:

```c
case 4: {  /* write(fd,buf,n) */
        uint32_t fd = sysarg(argbase,0), buf = sysarg(argbase,1), n = sysarg(argbase,2);
        char *tmp;

        if (n > GIOMAX) n = GIOMAX;      /* clamp: a short write is legal */

        tmp = malloc(n ? n : 1);
        if (!tmp) { e = ENOMEM; break; } /* allocation checked */

        guest_read(buf, tmp, n);         /* copy guest bytes into host buffer */
        gil_block_enter();               /* a full pipe/socket blocks -> drop GIL */
        rv = write(fd, tmp, n);
        if (rv < 0) e = errno;           /* capture errno immediately */
        gil_block_leave();               /* reacquire before touching shared state */
        free(tmp);
        break;
}
```

`read` (case 3) is the mirror image, with two extra wrinkles. First, if the fd
is an open *directory*, the read is served from a pre-built snapshot of the
directory in the guest's on-disk format rather than from the host (`dir_find`;
Linux refuses `read()` on a directory — see [08](08-io-filesystem.md)). Second,
it clamps with the literal `16 * 1024 * 1024` (the same value as `GIOMAX`),
allocates and checks, drops the GIL around the host `read`, captures `errno`,
and only scatters the result back to the guest (`guest_write(buf, tmp, rv)`) if
`rv >= 0`. `malloc(n ? n : 1)` avoids a zero-size allocation for a zero-length
transfer.

The socket send/recv paths (`send` 101, `recv` 102, `sendto` 133, `recvfrom`
125) and the vector calls (`writev` 121, `readv` 120, `recvmsg` 113) apply the
same `GIOMAX` clamp before allocating.

### 4.4 Capturing errno immediately

The idiom is `rv = host_call(...); if (rv < 0) e = errno;` — errno is read on
the very next line, before any other libc call (including `free`, `gil_block_
leave`, or a trace `fprintf`) can clobber it. `e` then carries the failure to
`syscall_finish`, which maps it to the guest through `syscall_ret`/`errno_h2g`.

### 4.5 The GIL discipline

apsim runs one host thread per guest LWP under a global interpreter lock (the
GIL), so exactly one thread interprets guest instructions at a time and apsim's
own data structures need no fine-grained locking (see
[06](06-lwp-gil-threads.md)). A syscall that can *block* in the host would, if
it held the GIL across the block, freeze every sibling LWP. The rule is
therefore: **drop the GIL around anything that can block, reacquire before
touching shared state.**

`gil_block_enter()` releases the GIL; `gil_block_leave()` reacquires it. Between
them the thread may sleep in the host kernel while another LWP runs guest code.
The bracket is placed tightly around the single blocking host call and the
`errno` capture — never around the argument decode or the structure translation,
which touch shared guest memory and must run under the lock. Calls that take the
bracket include `read`, `write`, `select`/`poll`, `pause`, `connect`, `accept`,
`recv`/`recvfrom`/`recvmsg`, `flock`, the blocking `msgrcv`/`msgsnd` arms of
`msgsys`, and the LWP park primitives. Non-blocking calls (`getpid`, `lseek`,
`dup`, `stat`, …) run entirely under the GIL with no bracket.

The interaction with §2.3 is deliberate: a signal delivered to a sibling can
interrupt the blocked host call, which returns `EINTR`; the GIL is reacquired,
`e = EINTR` propagates to `syscall_finish`, and the ERESTART filter decides
whether the guest sees it or the `chmk` is re-executed.

---

## 5. The `fcntl` file-status-flag translation

Guest file-status flags (the F_GETFL/F_SETFL word) use the 4.2BSD numbering,
which NetBSD inherited unchanged: `O_NONBLOCK` (FNDELAY) = `0x04`, `O_APPEND`
(FAPPEND) = `0x08`, `O_ASYNC` (FASYNC) = `0x40`. Linux uses entirely different
bit values (`O_NONBLOCK = 0x800`, `O_APPEND = 0x400`, `O_ASYNC = 0x2000`). The
low two bits (the access mode `O_RDONLY`/`O_WRONLY`/`O_RDWR`) happen to match.

Passing the word through raw was silently wrong, and the failure was concrete
(comment at the top of `apsim_syscall.c`):

> Passing them raw silently dropped O_NONBLOCK: guest 0x4 means nothing to
> Linux, so a pipe the guest set non-blocking stayed blocking — which left gdb's
> serial_event pipes blocking and hung its event loop's drain read
> (serial_event_clear) forever on the first empty poll.

The two translators are small and total (`apsim_syscall.c`):

```c
static int fl_g2h(int gf) {         /* guest BSD flags -> host */
        int hf = 0;
        if (gf & 0x04) hf |= O_NONBLOCK;
        if (gf & 0x08) hf |= O_APPEND;
        if (gf & 0x40) hf |= O_ASYNC;
        return hf;
}
static int fl_h2g(int hf) {         /* host flags -> guest BSD */
        int gf = hf & 3;            /* access mode matches */
        if (hf & O_NONBLOCK) gf |= 0x04;
        if (hf & O_APPEND)   gf |= 0x08;
        if (hf & O_ASYNC)    gf |= 0x40;
        return gf;
}
```

`fcntl` (case 92) applies them on the status-flag commands. In the BSD path,
`cmd == 3` (F_GETFL) returns `fl_h2g(fcntl(fd, F_GETFL))` and `cmd == 4`
(F_SETFL) issues `fcntl(fd, F_SETFL, fl_g2h(arg))`; all other commands pass
through (F_DUPFD/GETFD/SETFD share numbers with Linux, and `FD_CLOEXEC == 1` in
both). `open` (case 5) and `openat` (case 468) translate the same
`FNDELAY`/`FAPPEND` bits (plus `FCREAT`/`FTRUNC`/`FEXCL`) when composing the host
open flags.

NetBSD needs more than the status bits, because its higher `fcntl` command
*numbers* diverge from Linux's — the case has a full `switch (cmd)` mapping guest
command 0..12 to the host constants. The comment records the trap:

> NetBSD's higher fcntl cmds diverge from the host's — notably
> F_DUPFD_CLOEXEC=12 (Linux F_SETLEASE!), which ksh uses to stash /dev/tty at a
> high fd; passing it raw gave a non-tty fd and broke tcsetpgrp/job control.

So NetBSD command 3/4 still route through `fl_h2g`/`fl_g2h`, command 12 maps to
`F_DUPFD_CLOEXEC`, and NetBSD-specific commands 10 (`F_CLOSEM`, close every fd ≥
arg, skipping apsim's own internal channels via `pt_is_internal`) and 11
(`F_MAXFD`) are implemented directly.

---

## 6. Structure and errno translation (`apsim_io.c`)

The cases call out to `apsim_io.c` for the value/structure translation between
the two ABIs. The full converters are documented in
[08](08-io-filesystem.md); this section covers the errno map (which every case
uses through `syscall_ret`) and points at the rest.

### 6.1 `errno_h2g` — the BSD/Linux errno divergence

The first 34 errno values are the shared V7 inheritance and pass through
unchanged. Above 34 the two systems diverge completely, and a passthrough was
actively misleading — the comment is explicit:

> The first 34 are the shared v7 inheritance and pass through; above that Linux
> and BSD diverge completely — EAGAIN and EDEADLK are literally swapped, and the
> whole socket range (Linux 88-115) sits at BSD 36-61 — so a passthrough had
> NetBSD's perror decoding Linux ECONNREFUSED(111) as "Previous owner died".

`errno_h2g` (`apsim_io.c`) is therefore a `switch` on the host errno returning
the BSD number: `EAGAIN → 35` and `EDEADLK → 11` (the swap), and the entire
socket family remapped into 36–61 (`EINPROGRESS → 36`, `EALREADY → 37`,
`ENOTSOCK → 38`, … `ECONNREFUSED → 61`), plus the scattered higher ones
(`ELOOP → 62`, `ENAMETOOLONG → 63`, `EHOSTDOWN → 64`, `EHOSTUNREACH → 65`,
`ENOTEMPTY → 66`, `EDQUOT → 69`, `ESTALE → 70`, `ENOLCK → 77`, `ENOSYS → 78`,
`EIDRM → 82`, `ENOMSG → 83`, `EOVERFLOW → 84`, `EILSEQ → 85`). Anything not
named — including 1..34 — is returned verbatim. The BSD numbering here is common
to 4.2/4.3/NetBSD; v7/sys3 guests never saw an errno above 34, so the map is
harmless for them. Every error return funnels through this on its way into `R0`,
because `syscall_ret` calls `errno_h2g` (§1.4).

### 6.2 The structure converters

The other converters, each detailed in [08](08-io-filesystem.md), are:

- **stat** — one host `struct stat` fed to a family of *shaped* writers, each
  baking in one era's byte layout (the "route to a shaped handler, don't juggle
  numbers" rule, §3.2). `put_guest_stat` (32-byte 4.1, cases 18/28),
  `put_guest_stat42` (64-byte 4.2, cases 38/40/62), `put_guest_stat44` (96-byte
  4.4/COMPAT_12, also NetBSD 188-190), `put_guest_stat_nb30` (100-byte NetBSD
  COMPAT_30, 278-280/387-389), `put_guest_stat_nb` (124-byte NetBSD `__stat50`,
  439-441/466), `put_guest_stat_obsd32` (112-byte OpenBSD 2.7-5.4) and
  `put_guest_stat_obsd64` (128-byte OpenBSD 5.5+), dispatched by
  `put_guest_stat_obsd` on `Kobsd64`. The 96/100/112/128 divergence is real —
  OpenBSD widened `mode_t`/`nlink_t` and added a pad, so its 5.4 struct is *not*
  4.4's despite sharing an ancestor (see [08](08-io-filesystem.md)).
- **statfs / statvfs** — `put_guest_statfs44` (256-byte 4.4 `statfs`, 157/158),
  `put_guest_statfs_obsd` (562-byte OpenBSD `statfs` for `getfsstat`/`statfs`/
  `fstatfs` at 62/63/64), and `put_guest_statvfs` (NetBSD's 3268-byte `statvfs`
  for `__statvfs190`/`__fstatvfs190`, 483–485).
- **process table** — `kp2_fill` (NetBSD 680-byte `kinfo_proc2`, `KERN_PROC2`
  sysctl) and `kp_fill_obsd` (OpenBSD 608-byte `kinfo_proc`, `KERN_PROC`), both
  fed from one `hostproc_scan()` of the host `/proc`; this is what makes `ps`
  work (see [08](08-io-filesystem.md)).
- **sockaddr** — `sockaddr_g2h`/`sockaddr_h2g` translate between the guest
  `sockaddr` (with the 4.2 `{u16 family}` vs 4.3-Reno/NetBSD `{u8 len, u8
  family}` header ambiguity, resolved by `Knetbsd`) and the host form, and
  `sockopt_g2h` maps the `SOL_SOCKET` option numbers.
- **termios / sgttyb** — `do_tty` reflects the old 4.1 `sgttyb` flags and the
  NetBSD `termios` (`termios_g2h`/`termios_h2g`) onto host `termios`.
- **System V IPC** — `ipcperm_h2g`/`ipcperm_g2h`, `msqid_h2g`/`msqid_g2h`,
  `semid_h2g`, `shmid_h2g`, and `semcmd_g2h` translate the `*id_ds` structs and
  the `semctl` command numbers between the guest's 32-bit VAX layout and the
  host's LP64 SysV IPC (§7).

---

## 7. A tour of the coverage

The switch spans these families. Numbers are the guest syscall numbers; see the
cited section for the cross-cutting machinery.

- **File and directory I/O.** `open`/`openat` (5/468), `close` (6), `creat` (8),
  `read`/`write` (3/4), `readv`/`writev` (120/121), `pread`/`pwrite` (173/174),
  `lseek` (19, NetBSD 64-bit 199), `dup`/`dup2` (41/90), `fcntl` (92, §5),
  `pipe`/`pipe2` (42/453), `access` (33), `link`/`unlink`/`rename`/`symlink`/
  `readlink` (9/10/128/57/58), `chmod`/`chown`/`mkdir`/`rmdir`/`truncate`/
  `ftruncate` (15/16/136/137/129/130), and the whole NetBSD `*at` family
  (457–471). Directory reads and the on-disk directory formats are
  [08](08-io-filesystem.md).
- **stat family.** 18/28 (4.1), 38/40/62 (4.2), 188-190/278-280/439-441 (NetBSD
  COMPAT_12/30 and `__stat50`), 291-293 (OpenBSD 5.4), each routed to its shaped
  writer — §6.2.
- **Process lifecycle.** `fork`/`vfork` (2/66/282), `exec`/`execve` (11/59, via
  `do_execve` which gathers argv/envp out of the old image and rebuilds the
  stack), `exit` (1), `wait`/`wait3`/`__wait450` (7/84/449), `getpid` (20), the
  UID/GID getters and (no-op) setters (24/47/23/46/126/127/…), process groups
  and sessions (`setpgrp`/`getpgrp`/`setpgid`/`getpgid`/`getsid`/`setsid`
  39/81/82/207/286/147). The real-fork model means every guest process is a host
  process — see [06](06-lwp-gil-threads.md).
- **Signals and context.** The 4.2 reliable-signal API `sigvec`/`sigblock`/
  `sigsetmask`/`sigreturn`/`sigpause`/`sigstack` (108/109/110/103/139/111/112),
  the old 4.1 one-shot `ssig` (48), `kill`/`killpg` (37/146), and the NetBSD
  native path `__sigaction_sigtramp`/`__sigprocmask14`/`__sigsuspend14`/
  `__sigaltstack14`/`getcontext`/`setcontext` (340/293/294/281/307/308). All
  detailed in [05 — Signals](05-signals.md); their restart behavior is §2.
- **Sockets** (opt-in `APSIM_NET`). `socket`/`__socket30` (97/394),
  `socketpair` (135), `bind`/`connect`/`listen`/`accept` (104/98/106/99),
  `send`/`recv`/`sendto`/`recvfrom`/`sendmsg`/`recvmsg`
  (101/102/133/125/114/113), `shutdown` (134), `getsockname`/`getpeername`
  (150/141), `setsockopt`/`getsockopt` (105/118). Structures in
  [08](08-io-filesystem.md).
- **System V IPC** (`VAX11_UNIVERSE=svr2`). Three multiplexed calls dispatching on
  a leading selector: `msgsys` (49) → `{msgget,msgctl,msgrcv,msgsnd}`, `shmsys`
  (52) → `{shmat,shmctl,shmdt,shmget}`, `semsys` (53) → `{semctl,semget,semop}`,
  plus `lock`/`plock` (45). These translate the guest 32-bit `*id_ds` structs to
  host LP64 SysV IPC; the blocking arms (`msgrcv`/`msgsnd`) drop the GIL.
  Structures in [08](08-io-filesystem.md).
- **Time, clocks, and waiting.** `time` (13, BSD only), `gettimeofday`/
  `__gettimeofday50` (116/418), `times` (43, BSD only), `getitimer`/`setitimer`
  and their `__*50` forms (86/83/425/426), `getrusage`/`__getrusage50`
  (117/445), `nanosleep` (NetBSD/OpenBSD 32-bit-timespec `nanosleep` at 240,
  NetBSD 64-bit `__nanosleep50` at 430), `clock_gettime`/`clock_nanosleep`
  (427/477), `select`/`__select50` (93/417), `poll` (209), `kevent` (435/501,
  with the `EVFILT_*` machinery in [08](08-io-filesystem.md)). Several are
  honoured by `APSIM_EPOCH`/`APSIM_DET` for deterministic runs.
- **NetBSD LWP threads.** `_lwp_create`/`_lwp_exit`/`_lwp_wait`/`_lwp_kill`/
  `_lwp_ctl`/`_lwp_self`/… (309/310/312/318/325/…) and the park/unpark
  primitives (320/321/322/434/478). These are the thread substrate and are
  documented in [06 — LWP/GIL/threads](06-lwp-gil-threads.md).
- **ptrace.** `ptrace` (26, opt-in `APSIM_PTRACE`) serves every universe
  (the number and the `struct reg` order match across the BSD lineage and
  NetBSD). The cooperative tracer channel and the `pt_wait` integration in
  `wait`/`__wait450` are [09 — ptrace](09-ptrace.md).
- **Filesystem info and `sysctl`.** `statfs`/`fstatfs` (4.4 157/158; OpenBSD
  63/64), `getfsstat` (OpenBSD 62) — each writing the era's shaped `statfs` — and
  `__statvfs190`/`__fstatvfs190`/`__getvfsstat90` (483–485). `__sysctl` (202,
  the `Kvm` universes) answers the `CTL_KERN`/`CTL_HW`/`CTL_VM` nodes a program
  actually reads — `KERN_PROC`/`KERN_PROC2` (the process table behind `ps`, §6.2),
  `HW_PHYSMEM`/`HW_NCPU`, `KERN_CLOCKRATE`/`KERN_FSCALE`/`KERN_CP_TIME`,
  `KERN_ARND` — under both NetBSD and OpenBSD MIB numbers. `swapctl` (OpenBSD
  193) reports "no swap".
- **Miscellaneous.** `ioctl`/`stty`/`gtty` (54/31/32 via `do_tty`), `getrlimit`/
  `setrlimit` (144/145 and NetBSD 194/195), `getpriority`/`setpriority`
  (100/96), `gethostname` (87), `getgroups`/`setgroups` (79/80), `getpagesize`
  (64), `getdtablesize` (89), `sbrk`/`break` (17), `umask` (60), `sync`/`fsync`
  (36/95), `pathconf`/`fpathconf`/`lpathconf` (191/192/499), `__getcwd` (NetBSD
  296, OpenBSD 304), and the System III `utssys`/`ulimit` (57/63).

---

## 8. Summary for a maintainer

- The guest enters at `chmk` (`apsim_core.c` case `0xbc`), which snapshots
  `ChmkPC` and calls `do_syscall(operand, R[AP]+4)`. Arguments are read with
  `sysarg(argbase, i) = r32(argbase + 4*i)`; `chmk $0` is the indirect form with
  the real number in arg 0.
- Results go back through `syscall_ret`: carry set + `R0 = errno_h2g(err)` on
  error, carry clear + `R0/R1 = rv/rv2` on success.
- The coordinator is `syscall_trace_enter` → per-universe `sremap_apply` → the
  `switch` (whose ~320 case bodies are `#include`d from the 14 topical
  `apsim_sys_*.inc` fragments) → `syscall_finish`. `finish` owns the ERESTART
  decision (`syscall_should_restart` / `syscall_never_restarts`): a blocking
  `EINTR` is made invisible by backing `R[PC]` to `ChmkPC` unless an
  interrupt-semantics handler is about to run or the call is a never-restart one
  (select/poll/pause/sigpause/sigsuspend/kevent). Context-replacing calls (exit,
  successful execve, fork, sigreturn, setcontext, pipe) `return` before `finish`.
- The universes come from `../common/universes.tsv` (→ `universe.h`, `__univ`).
  Each renumbering universe has a **remap table** (`V8Remap`/`OpenbsdRemap`/
  `KnetbsdRemap`/`K44Remap`/`Knet2Remap`) applied before the switch, so the
  switch always sees a canonical number; the flags `Kern`/`Kv8`/`Knet2`/`K44`/
  `Knetbsd`/`Kopenbsd`(+`Kobsd64`)/`Kultrix`/`Ksys3`(+`Ksvr2`) gate the shape and
  era-only cases. They are chosen by `VAX11_UNIVERSE` and refined at image load
  (ELF ⇒ NetBSD unless OpenBSD forced; a.out auto-scans for 4.2 syscalls).
- Untrusted guest lengths are clamped to `GIOMAX` (16 MiB) before any
  guest-driven allocation; allocations are checked; `errno` is captured on the
  line after the host call; and the GIL is dropped
  (`gil_block_enter`/`gil_block_leave`) around any call that can block.
- `fcntl` file-status flags and `open` flags are translated bit-by-bit
  (`fl_g2h`/`fl_h2g`); errno is translated by `errno_h2g`; the larger structure
  converters live in `apsim_io.c` and are documented in
  [08](08-io-filesystem.md).

Continue with [05 — Signals](05-signals.md).
