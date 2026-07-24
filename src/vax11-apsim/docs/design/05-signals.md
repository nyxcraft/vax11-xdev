# 05 — Signals

This document describes how `apsim` receives host signals, decides what a guest
signal means, and delivers it to guest code — for the three historical BSD
signal ABIs (4.1 one-shot `ssig`, 4.2/4.3 reliable `sigvec`, and the NetBSD
`__sigaction_sigtramp` native frame). It assumes you have read
[00 — Overview](00-overview.md) (the two control loops) and
[02 — Instruction set](02-instruction-set.md) (`do_call`, the VAX call frame).

The code lives in `apsim_signal.c` (signal state, the host catcher, the two
synthetic-frame builders and the NetBSD native builder) and `apsim_lwp.c` (the
between-instruction deliverer `deliver_signals`, the per-LWP deliverability
tests, and `do_sigreturn`); the syscalls that install and manipulate signal
state are `case`s in `apsim_syscall.c:do_syscall`. The instruction loop that
invokes delivery is `apsim_core.c:exec`. The ptrace channel shares the file but
is documented separately in [09 — ptrace](09-ptrace.md).

Throughout, **guest signal numbers are BSD/VAX numbers 1..31** and **host signal
numbers are Linux numbers**; the two disagree, and that disagreement is the
first thing to get right.

---

## 1. The shape of the problem

A real BSD kernel delivers a signal by writing a frame onto the target
process's user stack and re-pointing the saved PC at the handler (its
`sendsig()`); the handler returns through a small libc trampoline that issues
`sigreturn(2)` to restore the interrupted context. apsim has no separate kernel
and no mode switch — the "user process" is the interpreter loop — so it
reproduces `sendsig()` *directly on the guest stack* and reproduces `sigreturn`
when the handler returns. Three things make this more than a mechanical port:

1. **Two eras of ABI.** A 4.1BSD binary calls `ssig` (one-shot `signal()`); a
   4.2/4.3 binary calls `sigvec` (reliable signals with a per-handler mask and a
   `sigcontext`); a NetBSD binary calls `__sigaction_sigtramp` and expects the
   kernel to enter a *registered libc trampoline* with a `siginfo_t` and a
   `ucontext_t`. apsim serves all three from one disposition table (§3),
   branching at delivery.

2. **Asynchrony.** Host signals arrive at arbitrary instants — inside the
   interpreter, inside a blocking host syscall, on any host thread — and a guest
   handler is guest code that cannot run from host signal context. So the host
   catcher does the minimum (record which signal is pending) and the interpreter
   delivers **between instructions**, where the guest machine is coherent (§5).

3. **Per-LWP state.** With NetBSD LWPs (one host `pthread` per guest thread,
   [06](06-lwp-gil-threads.md)), the blocked-signal mask and the on-signal-stack
   flag are per-thread, and a signal can be directed at a specific LWP
   (`_lwp_kill`). The machinery keeps its live per-LWP state in `_Thread_local`
   storage and routes thread-directed signals to the right host thread (§9).

---

## 2. Signal-number translation

4.xBSD/VAX and Linux agree on the low signal numbers by luck of shared history,
then diverge. apsim never passes a raw number across the boundary; every
crossing goes through `apsim_signal.c:sig_g2h` (guest→host) or the file-static
`sig_h2g` (host→guest).

### 2.1 Why translation is mandatory

For numbers 1..15 the two systems agree *except* at three points, and those
three collisions are exactly why a pass-through would misdeliver:

| number | 4.xBSD/VAX means | Linux means | consequence of not translating |
|---:|---|---|---|
| 7 | `SIGEMT` | `SIGBUS` | a guest EMT trap would look like a bus error |
| 10 | `SIGBUS` | `SIGUSR1` | a guest bus error would look like a user signal |
| 12 | `SIGSYS` | `SIGSYS` is Linux **31** | a guest bad-syscall signal would vanish |

Above 15 the encodings diverge broadly (BSD orders `URG STOP TSTP CONT CHLD`
as 16..20; Linux orders them 23,19,20,18,17), so every number is translated
explicitly rather than by any arithmetic.

### 2.2 The full map

`sig_g2h(g)` returns the Linux number for guest signal `g` (0 = "no host
equivalent"); `sig_h2g(h)` is the inverse (0 = "not forwarded to the guest").

| guest # | guest name | `sig_g2h` → host | host name | note |
|---:|---|---:|---|---|
| 1 | HUP | 1 | SIGHUP | identity |
| 2 | INT | 2 | SIGINT | identity |
| 3 | QUIT | 3 | SIGQUIT | identity |
| 4 | ILL | 4 | SIGILL | identity |
| 5 | TRAP | 5 | SIGTRAP | identity |
| 6 | IOT/ABRT | 6 | SIGABRT | identity |
| 7 | EMT | **0** | — | no Linux equivalent; cannot be forwarded from host |
| 8 | FPE | 8 | SIGFPE | identity |
| 9 | KILL | 9 | SIGKILL | identity |
| 10 | BUS | 7 | SIGBUS | **diverges** |
| 11 | SEGV | 11 | SIGSEGV | identity |
| 12 | SYS | 31 | SIGSYS | **diverges** |
| 13 | PIPE | 13 | SIGPIPE | identity |
| 14 | ALRM | 14 | SIGALRM | identity |
| 15 | TERM | 15 | SIGTERM | identity |
| 16 | URG | 23 | SIGURG | diverges |
| 17 | STOP | 19 | SIGSTOP | diverges |
| 18 | TSTP | 20 | SIGTSTP | diverges |
| 19 | CONT | 18 | SIGCONT | diverges |
| 20 | CHLD | 17 | SIGCHLD | diverges |
| 21 | TTIN | 21 | SIGTTIN | identity |
| 22 | TTOU | 22 | SIGTTOU | identity |
| 23 | IO | 29 | SIGIO | diverges |
| 24 | XCPU | 24 | SIGXCPU | identity |
| 25 | XFSZ | 25 | SIGXFSZ | identity |
| 26 | VTALRM | 26 | SIGVTALRM | identity |
| 27 | PROF | 27 | SIGPROF | identity |
| 28 | WINCH | 28 | SIGWINCH | identity |
| 29 | INFO (`^T`) | 16 | SIGSTKFLT | **bridge**, see below |
| 30 | USR1 | 10 | SIGUSR1 | diverges |
| 31 | USR2 | 12 | SIGUSR2 | diverges |

Two entries deserve comment. **`SIGEMT` (guest 7) → 0**: Linux has no EMT
signal, so a guest EMT can still be *raised internally* (an emulated fault or a
self-`kill`, which stay in guest numbering) but can never be *forwarded from a
host signal*. **`SIGINFO` (`^T`, guest 29) → SIGSTKFLT**: BSD's terminal-status
signal has no Linux twin, so apsim bridges it through the otherwise-unused Linux
`SIGSTKFLT` (16) in both directions — a guest-to-guest `kill -INFO` becomes a
host `kill(SIGSTKFLT)`, is caught, and round-trips back to guest signal 29.

`sig_h2g` is a straightforward reverse of the identity/divergent rows plus the
`SIGSTKFLT→29` bridge; host signals with no BSD meaning (Linux `SIGPWR`,
real-time signals other than `WAKESIG`) return 0 and are dropped by the catcher.

A related helper, `apsim_signal.c:wait_status_42`, translates a host `wait()`
status word into the guest's `(exit<<8)` / `(sig&0x7f)` / `(stopsig<<8)|0177`
encoding, mapping the embedded signal numbers host→guest so a guest that
inspects `WTERMSIG`/`WSTOPSIG` sees BSD numbers.

---

## 3. The disposition state

Per guest signal `s` (1..31), apsim keeps six parallel arrays. The first,
`Gsig[]`, is process-wide (a signal disposition is a property of the process,
not of a thread); the mask and stack state that vary per LWP are held elsewhere
(§7). All are indexed by *guest* signal number.

| array | type | meaning |
|---|---|---|
| `Gsig[32]` | `uint32_t` | disposition: `0`=`SIG_DFL`, `1`=`SIG_IGN`, else the **guest handler address** |
| `Gsig_reliable[32]` | `int` | `1` = installed via `sigvec`/`sigaction` (4.2+ reliable); `0` = installed via `ssig` (4.1 one-shot) |
| `Gsig_mask[32]` | `uint32_t` | `sv_mask` / `sa_mask` (word 0): extra signals blocked *while this handler runs* |
| `Gsig_flags[32]` | `uint32_t` | NetBSD `sa_flags` encoding (see §3.2) |
| `Gsig_onstack[32]` | `int` | `SV_ONSTACK`/`SA_ONSTACK`: run this handler on the alternate signal stack |
| `NbTramp[32]` | `uint32_t` | NetBSD per-signal native trampoline address (`__sigaction_sigtramp` vers 3); nonzero ⇒ deliver via the **native** frame (§10) |

`Gsig[s] > 1` throughout the code is the idiom for "a real handler is
installed" (i.e. not `SIG_DFL` and not `SIG_IGN`).

### 3.1 The three install paths

| syscall | `apsim_syscall.c` case | sets |
|---|---|---|
| `ssig(sig, h)` — 4.1 `signal()` | `case 48` | `Gsig=h`, `Gsig_reliable=0`, `Gsig_mask=0`, `Gsig_flags=0`; returns old handler |
| `sigvec(sig, vec, ovec)` — 4.2/4.3 | `case 108` | `Gsig=sv_handler`, `Gsig_mask=sv_mask`, `Gsig_reliable=1`, `Gsig_onstack=(svf&SV_ONSTACK)`, `Gsig_flags=(svf&SV_INTERRUPT)?0:2` |
| `__sigaction_sigtramp(sig,nsa,osa,tramp,vers)` — NetBSD | `case 340` | `Gsig=sa_handler`, `Gsig_mask=sa_mask[0]`, `Gsig_reliable=1`, `Gsig_flags=sa_flags`, `Gsig_onstack=(sa_flags&SA_ONSTACK)`, `NbTramp=(vers==3 && Gsig>1)?tramp:0` |

`struct sigvec` on the guest is `{ sv_handler@0, sv_mask@4, sv_onstack@8 }`;
`case 108` reads the flag word from offset 8 and splits it into `SV_ONSTACK`
(bit 0) and `SV_INTERRUPT` (bit 1). `struct sigaction` (NetBSD) is
`{ sa_handler@0, sa_mask@4 (a 16-byte sigset_t), sa_flags@20 }`; `case 340` uses
only word 0 of the mask and stores `sa_flags` verbatim.

Every install path that changes a disposition calls `sync_sigign(s)` (§9.3) so
the *host* disposition of the tty job-control signals tracks a guest `SIG_IGN`.

### 3.2 The `sa_flags` encoding

`Gsig_flags[]` uses the NetBSD `sa_flags` bit values, and both the older ABIs
are translated into it at their install site so the delivery code has a single
encoding to consult:

| bit | value | flag | effect at delivery |
|---:|---:|---|---|
| 0 | `0x01` | `SA_ONSTACK` | stored separately in `Gsig_onstack[]` (§3.1) |
| 1 | `0x02` | `SA_RESTART` | a blocking syscall interrupted by this signal is **re-issued**, not returned `EINTR` (see [04](04-syscalls.md) §restart) |
| 2 | `0x04` | `SA_RESETHAND` | disposition reverts to `SIG_DFL` on delivery (`Gsig[s]=0`) |
| 4 | `0x10` | `SA_NODEFER` | do **not** add `sigmask(s)` to the running mask during the handler |

- **`ssig` (4.1)** sets `Gsig_flags=0`, i.e. no `SA_RESTART`. This is deliberate:
  v7/4.1 semantics are that an interrupted slow syscall returns `EINTR`. (See
  `case 48`.)
- **`sigvec` (4.2)** maps its inverse-sense `SV_INTERRUPT` bit: `SV_INTERRUPT`
  *clear* (the 4.2 default) yields `Gsig_flags=2` (`SA_RESTART` — restart the
  syscall), `SV_INTERRUPT` *set* yields `Gsig_flags=0` (interrupt with `EINTR`).
  So the historical "4.2 restarts by default, 4.1 does not" behaviour falls out
  of the translation.

The restart decision itself lives in the syscall coordinator
(`apsim_syscall.c:syscall_should_restart`), which reads `Gsig_flags[s] & 2` for
each pending, unblocked signal; that interaction is documented in
[04 — System calls](04-syscalls.md). The delivery code here consults
`Gsig_flags` only for `SA_RESETHAND` and `SA_NODEFER`.

### 3.3 The two synthetic-frame ABIs at a glance

Both non-native ABIs enter the guest handler through the same VAX call
convention (`do_call`), but differ in what the handler is passed and in the mask
discipline:

|  | `ssig` (4.1, `Gsig_reliable=0`) | `sigvec` (4.2/4.3, `Gsig_reliable=1`) |
|---|---|---|
| handler signature | `h(sig, code, pc)` | `h(sig, code, scp)` |
| 3rd argument | interrupted PC (a bare address) | pointer to a `struct sigcontext` on the guest stack |
| disposition after delivery | reverts to `SIG_DFL` (one-shot) | stays installed |
| masking during handler | none | `sigmask(s) | Gsig_mask[s]` blocked |
| return | handler `ret`s (nothing to restore beyond regs) | `ret`/`sigreturn(2)` restores from the (possibly edited) `sigcontext` |

---

## 4. The host catcher and the pending set

apsim installs one host `sigaction` handler, `apsim_signal.c:on_host_signal`,
for every async signal it forwards, in `install_signal_handlers` (called once
from `main`). The set is deliberately **only the async signals**:

```
SIGHUP SIGINT SIGQUIT SIGTERM SIGALRM SIGPIPE SIGCHLD SIGCONT
SIGTSTP SIGTTIN SIGTTOU SIGWINCH SIGURG SIGIO SIGUSR1 SIGUSR2
SIGVTALRM SIGPROF SIGXCPU SIGXFSZ SIGSTKFLT
```

The **CPU-fault signals `SIGSEGV/SIGBUS/SIGILL/SIGFPE/SIGTRAP` are deliberately
NOT caught.** Catching them would mask genuine interpreter bugs behind a guest
fault handler; instead, a guest *emulated* fault reaches its handler through the
internal `raise_fault` path (§8), and a real host fault (an apsim bug) crashes
apsim visibly.

### 4.1 What the catcher records

The catcher runs in host signal context, where almost nothing is safe, so it
does the minimum: translate, marshal the siginfo into an async-signal-safe
pipe, set a gate.

```c
static void on_host_signal(int hs, siginfo_t *hi, void *uc) {
    int g = sig_h2g(hs);
    struct gsiginfo gi = {0};
    if (!g) return;                 /* host signal with no guest meaning: drop */
    if (hi) { ...compute gi from hi... }
    write(SigPipe[1], &(struct sigrec){g, gi}, sizeof ...); /* publish BEFORE the flag */
    Pending[g] = 1;                 /* per-signal pending flag (guest numbering) */
    SigRaised  = 1;                 /* cheap "something may be deliverable" gate */
}
```

The catcher does **not** write the shared `GSI[g]` slot. Because a host signal
can be delivered on *any* LWP thread (§7), an async multi-field write to `GSI[g]`
could be read torn by another thread building a frame — a genuine data race on a
non-atomic struct. Instead the catcher marshals the siginfo body into one record
on a **self-pipe** (`SigPipe`), and the delivering thread drains it into `GSI[g]`
synchronously, under the GIL, in `sig_drain` (called at the top of `deliver_one`
and `trace_stop`, right before they read the slot). So every write to `GSI[]` now
happens on the GIL-holding thread; the only cross-thread hand-off is the pipe,
whose `write`/`read` are async-signal-safe and atomic for a record this small.
The ordering is deliberate — the catcher writes the record **before** setting
`Pending[g]`, and the drain runs **after** the deliverer has observed
`Pending[g]` — so a delivery that sees the signal pending is guaranteed to find
its record already in the pipe, closing the window rather than merely narrowing
it. `sig_pipe_init` (re)creates the pipe at startup and in each fork child (a
child must not share the parent's pipe); the ends are moved off the guest fd
space, `CLOEXEC`, and non-blocking.

- `Pending[32]` is `volatile sig_atomic_t`: a per-guest-signal pending flag set
  in signal context and cleared by the deliverer. It is the process-directed
  pending set (thread-directed pending lives in `Cur->tpending[]`, §7).
- `SigRaised` is a single `volatile sig_atomic_t` the interpreter tests once per
  instruction (§5). It is a *hint* — "maybe something is deliverable" — cleared
  and re-armed by `deliver_signals`; it is never the source of truth about what
  is pending.

The handler is installed with `SA_SIGINFO` and, importantly, **without
`SA_RESTART`**:

- `SA_SIGINFO` gives the catcher the host `siginfo_t`, whose fields feed the
  guest's (child pid/status for `SIGCHLD`, sender pid/uid for a `kill`).
- **No `SA_RESTART`**: a forwarded signal must actually *interrupt* a blocking
  host syscall the guest is parked in (a `read` on a tty, a `wait`), so the
  interpreter regains control and can deliver it. `signal(3)` on glibc defaults
  to `SA_RESTART`, which silently ate this — e.g. `^Z` would never suspend a
  guest blocked in `read()`. This is why apsim installs with `sigaction` and an
  explicit zero.

### 4.2 Per-signal captured siginfo: `GSI[]`

`struct gsiginfo GSI[32]` holds one captured siginfo per guest signal, in guest
numbering/layout: `{ code, pid, uid, status, utime, stime, addr }`. A single
slot per signal mirrors the kernel's own non-queued behaviour (BSD signals do
not queue). It is filled from three sources, all writing the slot **under the
GIL**: the async catcher's record via `sig_drain` (§4.1), the self-`kill` path
(`apsim_syscall.c` `case 37`, which sets `code=0` = `SI_USER`, `pid`/`uid` =
ourselves), and the emulated-fault path (`raise_fault`, which sets `addr`/`code`)
— the latter two already run synchronously. It is consumed when a frame is built
— as the `code` argument of the synthetic frame and as the `siginfo_t` body of
the native frame — and then zeroed (native path) so it is one-shot like the
kernel's.

`SIGCHLD` (guest 20) gets special handling in the catcher: `si_status` is an
exit code for `CLD_EXITED` but a *signal number* for `CLD_KILLED/DUMPED/
STOPPED/CONTINUED`, and that signal number must be crossed to guest numbering
(`sig_h2g`) before it reaches the guest; the child's `si_utime`/`si_stime` are
forwarded so the guest's `wait3`/`SIGCHLD` handler sees real child CPU times.
Timer-generated signals (`si_code == SI_KERNEL`) are re-coded to NetBSD's
`SI_TIMER` (`-2`), and other negative `si_code`s (`SI_TKILL`, etc.) are flattened
to `SI_USER` (`0`).

---

## 5. Delivery between instructions

The interpreter loop, `apsim_core.c:exec`, checks for delivery at the top of
every iteration, before fetching the next opcode:

```c
for (;;) {
    if (--PreemptCtr <= 0) { ... gil_yield() ... }   /* LWP preemption (06) */

    if (R[PC] == SIG_RET_MAGIC)                       /* a handler just returned */
        do_sigreturn(SigDepth > 0 ? SigSave[SigDepth-1].scp : 0);

    if (SigRaised)
        deliver_signals();                            /* our sendsig() */

    ... fetch / decode / execute one instruction ...
}
```

Delivering **between** instructions (never mid-instruction) is the crux. At an
instruction boundary the guest register file (`R[]`, the condition codes) is a
coherent architectural state that can be snapshotted and later restored; midway
through a CISC string or decimal instruction it is not. This is the same
invariant a real CPU relies on when it takes an interrupt only at instruction
boundaries, and it is why the async host catcher does nothing but set a flag:
the actual `sendsig()` work happens here, synchronously, in the interpreter.

`SigRaised` is a cheap single-word gate so the common case (nothing pending)
costs one load per instruction. When it is set, `apsim_lwp.c:deliver_signals`
runs the real logic:

```c
void deliver_signals(void) {
    SigRaised = 0;
    for (s = 1..31) if (Cur->tpending[s] && !(Gsigmask & sigbit(s))) {
        Cur->tpending[s] = 0;
        ... deliver_one(s) (or trace_stop for a traced process) ...
        if (sigs_pending_any()) SigRaised = 1;
        return;                       /* at most one signal per boundary */
    }
    for (s = 1..31) if (Pending[s]   && !(Gsigmask & sigbit(s))) {
        Pending[s] = 0;
        ... deliver_one(s) ...
        if (sigs_pending_any()) SigRaised = 1;
        return;
    }
    if (sigs_pending_any()) SigRaised = 1;   /* nothing deliverable here; stay hot */
}
```

Key properties:

- **Thread-directed before process-directed.** A signal set by `_lwp_kill` in
  `Cur->tpending[]` is delivered before a process-wide `Pending[]` one.
- **At most one per boundary.** Each call delivers a single signal and returns;
  if anything remains, `SigRaised` is re-armed so the next boundary picks it up,
  so nested delivery happens naturally as boundaries recur.
- **Mask consulted per LWP.** A signal blocked in *this* LWP's `Gsigmask` is
  skipped and left pending; a sibling LWP that leaves it unblocked delivers it
  (POSIX per-thread masks — [06](06-lwp-gil-threads.md)).
- **`sigs_pending_any` keeps the gate honest.** `SigRaised` is cleared eagerly
  at entry; if a signal remains pending *anywhere* (blocked here, or destined
  for another LWP) it re-arms the gate so nothing is lost. Two signals arriving
  together (a subshell's `SIGCHLD` racing a `kill`) used to orphan the second.

For a traced process (`APSIM_PTRACE`, [09](09-ptrace.md)) `deliver_signals`
routes to `trace_stop(s)` instead of running the handler, unless the signal was
explicitly injected by the tracer (`PtInjectSig`) or is `SIGKILL`.

### 5.1 `deliver_one`: the dispatcher

`apsim_signal.c:deliver_one(s)` decides *how* to deliver:

```
h = Gsig[s]
h == 1 (SIG_IGN)  -> susp_restore(); return
h == 0 (SIG_DFL)  -> sig_dfl_action(s):
                       1 (ignore) -> susp_restore(); return
                       2 (stop)   -> kill(getpid(), SIGSTOP); susp_restore(); return
                       0 (term)   -> print "terminated by guest signal"; exit(128+s)
Knetbsd && NbTramp[s]  -> deliver_native_nb(s, h); return     (§10)
otherwise              -> synthetic sigcontext/frame path       (§6)
```

`sig_dfl_action(s)` encodes the BSD default dispositions: `URG CONT CHLD IO
WINCH INFO` (16,19,20,23,28,29) default to *ignore*; `STOP TSTP TTIN TTOU`
(17,18,21,22) default to *stop*; everything else *terminates*. A default-stop
is implemented by actually stopping the whole apsim process with a host
`SIGSTOP` (it resumes on `SIGCONT`, exactly as the guest expects). A
default-terminate exits the host process with status `128+s`, the shell
convention.

---

## 6. The synthetic frame (4.1 and 4.2)

For a non-native handler, `deliver_one` reproduces `sendsig()` by building a
frame on the **guest** stack and entering the handler through the VAX call
convention. Two pieces of state cooperate: a **host-side save slot** the
interpreter keeps to restore the interrupted context, and, for the reliable
ABI, a **guest-visible `sigcontext`** the handler may inspect or edit.

### 6.1 The host-side save: `SigSave` / `SigDepth`

```c
struct sigsave { uint32_t r[16]; int n, z, v, c; uint32_t scp; uint32_t oldmask; };
_Thread_local struct sigsave SigSave[SIG_MAXNEST];   /* SIG_MAXNEST = 16 */
_Thread_local int SigDepth;
```

Before entering the handler, `deliver_one` snapshots the full interrupted
context — all 16 registers and the four condition-code bits — into
`SigSave[SigDepth]`, records the mask to reinstate on return (`oldmask`), and the
guest `sigcontext` address (`scp`, or 0 for the one-shot ABI). `SigDepth` is the
nesting depth; a handler interrupted by another signal pushes a second slot.
`SIG_MAXNEST` (16) bounds it; exceeding it is a fatal `die` (a runaway nest is
a bug, not a recoverable condition).

`SigSave` is `_Thread_local`: each LWP nests its own handlers.

`oldmask` is chosen carefully: if the signal is being delivered out of a
`sigsuspend`/`sigpause` wait, the mask to reinstate when the handler returns is
the *pre-suspend* mask, not the temporary wait mask (`Susp_pending ? Susp_mask :
Gsigmask`, then `Susp_pending = 0`). Otherwise the temporary wait mask would
leak past the handler. See §8.

### 6.2 The guest `sigcontext` (reliable path only)

For `Gsig_reliable[s]`, `deliver_one` first applies the reliable-signal mask
discipline, optionally switches to the alternate stack, then pushes a 7-longword
`struct sigcontext` (28 bytes) onto the guest stack:

```
guest stack, growing down            (offsets from scp = new R[SP])
  +----------------------+  scp+24   sc_ps      packed condition codes (pack_ps())
  |  saved PSL (ps)      |
  +----------------------+  scp+20   sc_pc      interrupted PC
  |  saved PC            |
  +----------------------+  scp+16   sc_ap      interrupted AP
  |  saved AP            |
  +----------------------+  scp+12   sc_fp      interrupted FP
  |  saved FP            |
  +----------------------+  scp+8    sc_sp      interrupted SP
  |  saved SP            |
  +----------------------+  scp+4    sc_mask    mask to restore (the oldmask above)
  |  old signal mask     |
  +----------------------+  scp+0    sc_onstack were we on the signal stack?
  |  onstack flag        |
  +----------------------+  <- scp
```

This is a superset of the historical 4.2 `struct sigcontext` (which is
`{onstack, mask, sp, pc, ps}`), carrying `fp` and `ap` as well so a handler that
edits the context — or a plain `sigreturn(2)` — can restore the complete frame.
`deliver_one` records `scp` into `SigSave[SigDepth].scp`; `do_sigreturn` reads
the fields back from it (§7), which is what makes handler edits to `sc_pc`/
`sc_sp` take effect.

The reliable path also, before building the frame:

- adds `Gsig_mask[s]` to `Gsigmask`, and `sigmask(s)` too unless `SA_NODEFER`;
- clears `Gsig[s]` to `SIG_DFL` if `SA_RESETHAND`;
- if `SA_ONSTACK` and an alternate stack exists and we are not already on it,
  switches `R[SP]` to `AltSp` and sets `Gonstack` (§8).

For the **one-shot** path (`Gsig_reliable == 0`) none of that happens: the
disposition reverts (`Gsig[s] = 0`), no masking is applied, and the third
handler argument is simply the interrupted PC (`scp = ipc`,
`SigSave[SigDepth].scp = 0`).

### 6.3 Entering the handler: `do_call` and the sentinel return PC

Both synthetic paths finish by laying the handler's arguments on the guest stack
right-to-left, then entering via the ordinary VAX call machinery:

```c
R[SP] -= 4; w32(R[SP], scp);          /* arg3: scp (4.2) or interrupted pc (4.1) */
R[SP] -= 4; w32(R[SP], code);         /* arg2: fault subcode, else 0            */
R[SP] -= 4; w32(R[SP], s);            /* arg1: signo                            */
R[SP] -= 4; w32(R[SP], 3);            /* the CALLS/CALLG argument count          */
arglist = R[SP];
R[PC]  = SIG_RET_MAGIC;               /* 0xfffffffe                             */
do_call(h, arglist, /*is_calls=*/1, 3);
```

`arg2` (`code`) is the hardware subcode for the fault signals `ILL TRAP FPE BUS
SEGV` (4,5,8,10,11), taken from `GSI[s].code`; it is 0 for every other signal,
as on the historical kernels.

The trick is `R[PC] = SIG_RET_MAGIC` **before** `do_call`. `do_call`
([02](02-instruction-set.md)) builds a normal VAX call frame and stores the
*current* `R[PC]` as the frame's return address — so it records `SIG_RET_MAGIC`
(`0xfffffffe`) as the place the handler returns to. When the guest handler
finishes with an ordinary `ret`, `do_ret` pops that return address into `R[PC]`,
and the very next turn of `exec` sees `R[PC] == SIG_RET_MAGIC` and calls
`do_sigreturn`.

`0xfffffffe` is a sentinel: a non-canonical guest address that no real code
occupies, so it is unambiguous. On a real BSD kernel the handler returns into a
libc trampoline that issues `sigreturn(2)`; apsim collapses that trampoline into
a single magic PC that the interpreter recognizes directly. This means a 4.1/4.2
guest handler that simply `ret`s (the overwhelmingly common case) is restored
with no cooperation from guest libc at all — and a guest that *does* call
`sigreturn(2)` explicitly (§7) reaches the same code.

---

## 7. `sigreturn`

`apsim_lwp.c:do_sigreturn(scp)` restores the interrupted context. It is reached
two ways, which converge here:

1. **The sentinel path.** `exec` sees `R[PC] == SIG_RET_MAGIC` after a handler
   `ret` and calls `do_sigreturn(SigSave[SigDepth-1].scp)` — passing the
   `sigcontext` pointer recorded when the frame was built.
2. **An explicit `sigreturn(2)`.** `apsim_syscall.c` `case 103`/`case 139`
   (4.3/4.2 numbers) reads the guest's `scp` argument and calls
   `do_sigreturn(scp)` directly, then returns from `do_syscall` without
   committing an `R0`/`R1` — the context is fully replaced.

```c
void do_sigreturn(uint32_t scp) {
    if (SigDepth <= 0) die(...);
    SigDepth--;
    for (k = 0..11) R[k] = SigSave[SigDepth].r[k];      /* r0..r11 always from the host save */
    if (scp) {                                          /* 4.2 reliable: honor the sigcontext */
        Gonstack  = r32(scp + 0);
        Gsigmask  = r32(scp + 4);
        R[SP]     = r32(scp + 8);
        R[FP]     = r32(scp + 12);
        R[AP]     = r32(scp + 16);
        R[PC]     = r32(scp + 20);
        unpack_ps(  r32(scp + 24));
    } else {                                            /* 4.1 one-shot: from the host save */
        R[SP]=...r[SP]; R[FP]=...r[FP]; R[AP]=...r[AP]; R[PC]=...r[PC];
        CC_* = SigSave[SigDepth].n/z/v/c;
        Gsigmask = SigSave[SigDepth].oldmask;
    }
    SigRaised = 1;   /* a signal blocked during the handler may now be deliverable */
}
```

The split matters:

- `r0..r11` (the caller-clobberable and general registers) always come from the
  host-side `SigSave` snapshot — the guest cannot meaningfully rewrite those
  through the `sigcontext`, which only carries `sp/fp/ap/pc/psl`.
- For the **reliable** path (`scp != 0`) the CPU/stack/mask state comes from the
  **guest `sigcontext`**, which the handler may have edited. This is what makes
  a handler that adjusts `sc_pc` (to skip a faulting instruction) or `sc_sp` (to
  unwind), and a plain `sigreturn(2)`, both work: the interpreter honors whatever
  the guest left in the frame.
- For the **one-shot** path (`scp == 0`) there is no guest `sigcontext`, so
  everything — including the condition codes and the restored mask — comes from
  the host `SigSave` slot.

Finally `SigRaised` is set: a signal that was blocked during the handler (via
`sigmask(s)`/`Gsig_mask`) may now be deliverable under the restored mask, so the
gate must be re-armed for the next boundary.

Note the **native NetBSD path does not use `do_sigreturn` or `SigSave` at all**
— it returns through `setcontext` (§10). `SigSave`/`SigDepth`/`SIG_RET_MAGIC`
are exclusively the synthetic (4.1/4.2) mechanism.

---

## 8. Masking and the alternate stack

The blocked-signal mask and alternate-stack state are **per-LWP**, so they live
in `_Thread_local` storage:

```c
_Thread_local uint32_t Gsigmask;   /* blocked-signal mask, BSD sigmask() bits    */
_Thread_local int      Gonstack;   /* nonzero while running on the signal stack   */
_Thread_local uint32_t AltSp;      /* alternate signal-stack pointer, 0 = none    */
int Gsig_onstack[32];              /* per-signal SA_ONSTACK/SV_ONSTACK (process)  */
```

`Gsigmask` uses the BSD `sigmask(s) = 1 << (s-1)` bit convention; the macro is
`sigbit(s)` in the source. There is no `sigmask` *syscall* — `sigmask` is a
userspace macro, and apsim reproduces it as `sigbit`. The mask primitives are:

| syscall | case | effect |
|---|---|---|
| `sigblock(m)` | `case 109` | `Gsigmask |= m`; returns old |
| `sigsetmask(m)` | `case 110` | `Gsigmask = m`; returns old; sets `SigRaised` (unblocking may free a pending signal) |
| `__sigprocmask14(how,set,oset)` (NetBSD) | `case 293` | `SIG_BLOCK/UNBLOCK/SETMASK` on word 0; **`SIGKILL`/`SIGSTOP` are forced unblockable** (`Gsigmask &= ~(sigmask(9)|sigmask(17))`) |

Each mask change calls `sync_tty_sigs()` (§9.3) — blocking a tty stop signal
flips its *host* disposition — and the two that can *unblock* set `SigRaised` so
a now-deliverable pending signal is picked up at the next boundary.

### 8.1 The alternate signal stack

`AltSp` is the top of the alternate stack (stacks grow down on the VAX, so it is
`ss_sp + ss_size`). It is set by:

- `sigstack(ss, oss)` — `case 112` — the 4.2 form, `{ ss_sp, ss_onstack }`,
  which stores `ss_sp` directly;
- `__sigaltstack14(ss, oss)` — `case 281` — the NetBSD form, `{ ss_sp, ss_size,
  ss_flags }`, which stores `ss_sp + ss_size`, or clears `AltSp` on
  `SS_DISABLE`.

A handler with `Gsig_onstack[s]` set runs on `AltSp` **iff** an alternate stack
exists and the LWP is not already on it (`Gsig_onstack[s] && AltSp && !Gonstack`
in both the synthetic and native builders). When it switches, it records the old
"were we on the signal stack" bit in the frame (`sc_onstack` synthetically, the
`_UC_SETSTACK/_UC_CLRSTACK` flag natively) so `sigreturn`/`setcontext` restores
`Gonstack` correctly and a nested signal does not re-switch onto a stack already
in use.

### 8.2 `sigsuspend` / `sigpause`

`sigsuspend`/`sigpause` atomically install a temporary mask and wait for a
signal — and the *original* mask must be reinstated only **after** the woken
signal's handler runs, not before it is even delivered, or the handler (running
under the already-restored mask) might itself be blocked and the guest would
spin re-issuing the wait. apsim tracks this with two `_Thread_local` fields and
a helper:

```c
_Thread_local uint32_t Susp_mask;   /* the pre-suspend mask, to reinstate later */
_Thread_local int      Susp_pending;

void sig_suspend(uint32_t newmask) {  /* case 111 sigpause / case 294 __sigsuspend14 */
    Susp_mask = Gsigmask; Susp_pending = 1; Gsigmask = newmask;
    for (;;) {
        if (sig_deliverable_here()) return;      /* atomic: already pending? go */
        gil_block_enter(); pause(); gil_block_leave();   /* drop the GIL, sleep */
    }
}
```

The `sig_deliverable_here` check before `pause()` is the atomicity a bare
`pause()` lacks: if the awaited signal already arrived (e.g. a just-stopped
job's `SIGCHLD` landed before the guest reached its wait), the loop returns
immediately instead of sleeping forever. The GIL is dropped around `pause()` so
sibling LWPs run ([06](06-lwp-gil-threads.md)).

When the wait ends the syscall sets `errno = EINTR` (both cases are in
`syscall_never_restarts`, so the coordinator never restarts them —
[04](04-syscalls.md)). The pre-suspend mask is reinstated one of two ways:

- if the woken signal has a **handler**, `deliver_one` captures `Susp_mask` into
  `SigSave[].oldmask` (clearing `Susp_pending`) and `do_sigreturn` restores it
  when the handler returns;
- if the woken signal is **ignored or default-ignored/stopped**, `deliver_one`
  calls `susp_restore()`, which reinstates `Gsigmask = Susp_mask` right away.

---

## 9. Per-LWP routing

With multiple LWPs (one host thread each, all under the GIL —
[06](06-lwp-gil-threads.md)), a signal can be **process-directed** (any LWP that
leaves it unblocked may take it) or **thread-directed** (aimed at one LWP by
`_lwp_kill`). apsim keeps a second pending set per LWP:

```c
struct glwp { ... volatile sig_atomic_t tpending[32]; ... };   /* thread-directed */
_Thread_local struct glwp *Cur;                                /* this thread's LWP */
```

### 9.1 The deliverability tests

- `apsim_lwp.c:sig_deliverable_here()` — is *this* LWP able to deliver something
  now? For each `s`, unblocked by `Gsigmask` and set in either `Pending[s]`
  (process-directed) or `Cur->tpending[s]` (thread-directed) ⇒ yes. A parked LWP
  that sees this wakes with `EINTR` so the exec loop can deliver.
- `apsim_lwp.c:sigs_pending_any()` — is *anything* pending anywhere?
  `Pending[]` for any process-directed signal, or `Lwp[i].tpending[]` for any
  live LWP. Used to keep `SigRaised` hot when this LWP cannot itself deliver
  (blocked here, or thread-directed at a sibling). Called under the GIL, so
  reading the `Lwp[]` table is safe.

`deliver_signals` (§5) drains `Cur->tpending[]` before `Pending[]`, so a
thread-directed signal is honored ahead of a process-wide one on the same LWP.

### 9.2 `_lwp_kill` and the wake signal

`_lwp_kill(lwp, sig)` — `apsim_syscall.c` `case 318` — sets
`t->tpending[gs] = 1`, arms `SigRaised`, and calls `lwp_poke(t)` to rouse the
target thread. `lwp_poke` (`apsim_lwp.c`) matters because the target thread may
be **blocked in a host syscall on its own host thread**, where setting
`SigRaised` does nothing — the target is not at a guest instruction boundary.
`lwp_poke` therefore:

- if the target is parked on its condvar, wakes it with `EINTR`;
- always `pthread_kill(t->th, WAKESIG)` — a real-time host signal whose only
  purpose is to make a blocking host syscall in that thread return `EINTR`, so
  the thread unwinds to a guest boundary and delivers.

`WAKESIG` is `SIGRTMIN + 2`; its handler `apsim_signal.c:on_wake_signal` is an
empty function installed **without `SA_RESTART`** in `install_signal_handlers`.
The handler does nothing — *the interruption is the entire point*. Because
`WAKESIG` has no guest meaning, `sig_h2g(WAKESIG) == 0` and `on_host_signal`
would drop it anyway; it is handled by its own no-op handler instead so it never
even enters the forwarding path.

`lwp_poke` is a no-op for `t == Cur` (a self-directed signal is delivered at the
caller's own next boundary) and is called holding the GIL, so the target is
guaranteed to be parked, blocked in a syscall, or waiting for the GIL — never
mid-instruction — which is why there is no lost-wakeup: a target that parks
right after the poke re-checks `sig_deliverable_here` inside `lwp_park_wait`.

### 9.3 tty job-control: mirroring `SIG_IGN` to the host

One subtlety bridges guest and host disposition. The **host** kernel consults
*its own* disposition table when a background process touches the controlling
tty (a `read` raises `SIGTTIN`; a `write`/`TIOCSPGRP` raises `SIGTTOU`), and for
an orphaned process group it turns "would stop" into `EIO`/`ENOTTY`. A
job-control shell ignores `SIGTTOU` precisely so it can reclaim the terminal with
`tcsetpgrp` from the background. If the guest's `SIG_IGN` (or a block) is not
mirrored onto the host, the host sees a *caught* signal and fails the reclaim
with `ENOTTY`.

`apsim_signal.c:sync_sigign(s)` handles this for `s` ∈ {18 TSTP, 21 TTIN, 22
TTOU}: when the guest ignores **or blocks** the signal, the host disposition is
set to `SIG_IGN`; otherwise it is set back to the forwarding catcher. It is
called from every disposition-install case and, via `sync_tty_sigs()`, from
every mask change — because blocking one of these now flips its host disposition.
Honoring the *block* (not just the ignore) is required: `csh` blocks `SIGTTOU`
around `tcsetpgrp`, and without mirroring the block the host keeps raising
`SIGTTOU` → `EINTR` → `ERESTART` while the guest can never deliver it (blocked),
livelocking the ioctl.

---

## 10. The NetBSD native trampoline path

NetBSD 10/vax libc does not want the kernel to call the handler directly. It
registers a libc **trampoline** (`__sigtramp_siginfo_3`, "vers 3") via
`__sigaction_sigtramp`, and expects the kernel's `sendsig` to enter that
trampoline with a `siginfo_t` and a `ucontext_t` on the stack. The trampoline
calls the handler and then re-enters the kernel with `setcontext(&uc)`. apsim
reproduces exactly this in `apsim_signal.c:deliver_native_nb`, selected by
`deliver_one` when `Knetbsd && NbTramp[s]` (§5.1).

Why a separate path at all, when the synthetic path works? Because on the native
path **all delivery state lives in guest memory** — the `siginfo_t`, the
`ucontext_t`, the return address — so a handler that `longjmp`s out (never
returns, never calls `setcontext`) simply abandons its guest frame, exactly as
on the real kernel. The synthetic path, by contrast, holds a host-side `SigSave`
slot per delivery; a `longjmp`ing handler leaks that slot, and with
`SIG_MAXNEST == 16` interactive `sh`'s `^C`-`longjmp` used to die after 16 of
them. The native path has no host-side per-delivery state to leak.

### 10.1 The native frame

`deliver_native_nb` builds three structures on the guest stack (on `AltSp` if
`SA_ONSTACK` applies), highest address first:

```
guest stack, growing down

   ucontext_t  (104 bytes)         <- ucp
     +0    uc_flags   = _UC_SIGMASK(0x01) | _UC_CPU(0x04)
                        | (Gonstack ? _UC_SETSTACK(0x00010000)
                                    : _UC_CLRSTACK(0x00020000))
     +4    uc_link    = 0
     +8    uc_sigmask = oldmask         (16 bytes; only word 0 used)
     +24   uc_stack   = 0               (12 bytes; kernel zeroes it)
     +36   uc_mcontext:
             +36..+80   r0..r11   (12 longs)
             +84        ap
             +88        fp
             +92        sp
             +96        pc
             +100       psl       (pack_ps())

   siginfo_t  (128 bytes)          <- sip
     +0    si_signo = s
     +4    si_code  = GSI[s].code
     +8    si_errno = 0
     +12   union:  SIGCHLD -> _child{pid,uid,status,utime,stime}
                   ILL/TRAP/FPE/BUS/SEGV -> _fault{addr, trap=0}
                   else (kill-style) -> _rt{pid, uid}

   struct trampoline3  (16 bytes)  <- sp = new R[SP] = R[AP]
     +0    3        (callg argument count)
     +4    s        (arg1: signo)
     +8    sip      (arg2: &siginfo)
     +12   ucp      (arg3: &ucontext)
```

Then it applies the same reliable-signal discipline as §6.2 —
`SA_RESETHAND` clears `Gsig[s]`, `Gsigmask |= Gsig_mask[s]`, `Gsigmask |=
sigmask(s)` unless `SA_NODEFER`, set `Gonstack` if it switched stacks — zeroes
`GSI[s]` (one-shot, like the kernel), and enters the trampoline:

```c
R[FP] = h;            /* the handler                         */
R[SP] = sp;           /* below the three structs             */
R[AP] = sp;           /* -> the {3, sig, &si, &uc} arg list  */
R[PC] = NbTramp[s];   /* the registered libc trampoline      */
```

The registered trampoline is now entered as ordinary guest code. It runs `callg
(ap),(fp)` — i.e. `handler(sig, &siginfo, &ucontext)` — and, when the handler
returns, `setcontext(&uc)`.

### 10.2 The native return: `setcontext`

`setcontext(ucp)` is `apsim_syscall.c` `case 308`. It reads the flag word and
restores selectively:

- `_UC_CPU (0x04)` ⇒ restore `r0..r11`, `ap/fp/sp/pc`, and the PSL from
  `uc_mcontext`;
- `_UC_SIGMASK (0x01)` ⇒ `Gsigmask = uc_sigmask[0]`, again forcing
  `SIGKILL`/`SIGSTOP` unblockable;
- `_UC_SETSTACK (0x00010000)` / `_UC_CLRSTACK (0x00020000)` ⇒ set/clear
  `Gonstack`;
- set `SigRaised` (the mask change may free a pending signal) and return from
  `do_syscall` without committing an `R0` — the context is fully replaced.

Because `setcontext` restores from `ucp` (which the handler may have edited) and
the whole frame is guest memory, the native path gives a NetBSD handler the full
`ucontext` semantics — modifying `uc_mcontext.pc`, chaining contexts, or
abandoning the frame with `longjmp` — for free. `getcontext` (`case 307`) is its
counterpart, snapshotting the live context into a guest `ucontext_t` with `r0`
pre-set to 0 so a later `setcontext` "returns from `getcontext`" with success.

---

## 11. Emulated CPU faults

The fault signals (`SIGILL SIGTRAP SIGFPE SIGBUS SIGSEGV`) reach guest handlers
through a different door, because — per §4 — apsim deliberately does *not* catch
the host versions. When the interpreter detects an emulated fault (an illegal
opcode, a reserved operand, an emulated arithmetic trap), the instruction site
calls `apsim_lwp.c:raise_fault(s)` with the *guest* signal number:

```c
int raise_fault(int s) {
    if (Traced && s not blocked) { ...set GSI[s]; Pending[s]=1; SigRaised=1; return 1; }
    if (Gsig[s] > 1 && s not blocked) {              /* a handler is installed */
        GSI[s].code = 1;      /* generic per-signal subcode */
        GSI[s].addr = R[PC];  /* close enough for si_addr    */
        Pending[s] = 1; SigRaised = 1;
        return 1;             /* caller aborts the instruction; loop delivers */
    }
    return 0;                 /* no handler: caller reports the fault and halts */
}
```

A `return 1` means "a handler exists (or we are traced); abort this instruction,
back `R[PC]` up to it, and let the between-instruction deliverer run the handler"
— so an emulated fault is delivered by the *same* `deliver_signals` path as an
async signal, just seeded synchronously. A `return 0` means "no guest handler":
the caller reports the fault and halts, so a genuine interpreter gap (an
unimplemented opcode) stays visible rather than being papered over by a default
`SIG_DFL` terminate. Single-stepping under a debugger uses the same mechanism —
after one instruction `exec` sets `Pending[SIGTRAP]` with subcode `TRAP_TRACE`
so the next boundary produces a trace-stop ([09](09-ptrace.md)).

---

## 12. Summary of the delivery paths

```
  host signal        _lwp_kill / self-kill      emulated fault
  on_host_signal     case 318 / case 37         raise_fault
  Pending[g]=1       tpending[]/Pending[]=1     Pending[s]=1
        \                    |                       /
         `------------ SigRaised=1 -----------------'
                             |
     exec(): between-instruction check  ->  deliver_signals()   (apsim_lwp.c)
                             |
                        deliver_one(s)                           (apsim_signal.c)
        _____________________|______________________________________
       |                     |                                      |
  SIG_IGN / SIG_DFL   synthetic frame (4.1/4.2)     NetBSD native (Knetbsd && NbTramp)
  ignore/stop/term    SigSave + (4.2) sigcontext    siginfo_t + ucontext_t in guest mem
                      do_call, R[PC]=SIG_RET_MAGIC   R[PC]=NbTramp -> callg -> handler
                             |                                      |
                      ret -> exec sees SIG_RET_MAGIC        ret -> setcontext(&uc)
                             |                                      |
                      do_sigreturn(scp)                     case 308 setcontext
```

Related reading: the **ERESTART / SA_RESTART** interaction that decides whether
an interrupted blocking syscall returns `EINTR` or re-issues is in
[04 — System calls](04-syscalls.md); the **per-LWP scheduling, park/unpark, and
GIL** that the wake signal and `lwp_poke` plug into are in
[06 — LWPs, the GIL, and threading](06-lwp-gil-threads.md); the **`trace_stop`
routing** that intercepts delivery for a traced process is in
[09 — The cooperative ptrace channel](09-ptrace.md).
