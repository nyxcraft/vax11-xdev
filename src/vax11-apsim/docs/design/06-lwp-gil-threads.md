# 06 — LWPs, the GIL, and threading

This document describes how apsim runs a multithreaded NetBSD guest: one real
host `pthread` per guest LWP, a single global interpreter lock (the **GIL**) that
serializes guest-code interpretation, the park/unpark/wait scheduling that
libpthread drives, how a multithreaded process survives `fork`, and how a signal
is routed to one specific LWP. It assumes you have read
[00 — Overview](00-overview.md); the signal machinery this composes with is
[05 — Signals](05-signals.md), the syscall coordinator that hosts the `_lwp_*`
cases is [04 — System calls](04-syscalls.md), and `fork`/`execve` image handling
is [07 — Process loading](07-process-loading.md).

The scheduler primitives (`gil_*`, `lwp_*`) live in **`apsim_lwp.c`**; the
`_lwp_*` guest syscall cases that call them live in **`apsim_syscall.c`**; the
preemption tick lives in the interpreter loop, **`apsim_core.c:exec`**. One
wrinkle: the backing *storage* for the LWP table and its counters (`Lwp[]`,
`Cur`, `Nlwp`, `LidNext`, `PreemptCtr`, and the `NLWP` / `LWP_*` /
`PREEMPT_SLICE` macros) is defined at the tail of **`apsim_signal.c`**, with the
macros and `extern` declarations mirrored in `apsim.h`; `apsim_lwp.c` defines
`Gil_*` and the condvar plumbing. This split is historical — treat `apsim_lwp.c`
plus the LWP tail of `apsim_signal.c` as one subsystem.

---

## 1. The model and why it exists

### 1.1 One host thread per guest LWP

An **LWP** (Light-Weight Process) is NetBSD's kernel-thread primitive: one guest
thread of execution. Every LWP in a guest process shares the *one* guest page
table — the same sparse address space described in
[01 — The guest machine](01-guest-machine.md) — so guest threads share memory
for free, the part a real kernel works hardest for and the part trivial here:
one `R[]`-addressable memory image that every LWP sees.

apsim runs each guest LWP on its own real host `pthread`, spawned by
`_lwp_create` (`apsim_syscall.c` case 309, entry point
`apsim_lwp.c:lwp_thread_main`). The initial thread of the process is adopted as
LWP 1 (`apsim_lwp.c:lwp_main_init`). There is no green-thread swap area, no
save/restore of a register bank: the per-LWP CPU context *is* the host thread's
thread-local storage.

### 1.2 The per-LWP context lives in `__thread` storage

Everything that is "the current VAX CPU state" is declared `_Thread_local` and so
is naturally private to each host thread: `R[16]` and `CC_N/CC_Z/CC_V/CC_C` (the
registers and condition codes, `apsim_core.c`); `Gsigmask` (this LWP's
blocked-signal mask — POSIX per-thread masks, [05](05-signals.md)); the
signal-delivery state `Gonstack`/`AltSp`, `SigSave[]`/`SigDepth`,
`Susp_mask`/`Susp_pending`; `NB_lwp_private` (the guest's TLS/TCB pointer from
`_lwp_setprivate`); the per-thread interpreter state `ChmkPC`/`TraceStep`/
`PreemptCtr`; and `Cur`, the pointer to *this* thread's `struct glwp`.

Because all of that is TLS, a "context switch" between guest LWPs is not a copy
of anything. It is simply **which host thread currently holds the GIL**. The
thread that holds the GIL is the one interpreting; its TLS is the live CPU. When
it drops the GIL and a sibling takes it, the sibling's own TLS is the live CPU —
nothing is marshalled.

`struct glwp` therefore holds only *scheduling bookkeeping* plus the wake condvar,
never the machine context of a running LWP. (The one exception,
`start_R[]/start_cc[]/start_priv/start_sigmask`, is a *one-shot* handoff: the
initial context a freshly created thread copies **into its own TLS** before it
begins interpreting, then never touches again — see §4.3.)

### 1.3 The GIL, and why it replaced the cooperative scheduler

Sharing one address space across real host threads means apsim's own data — the
guest page table, the fd table, the signal tables, the LWP table itself, `malloc`
arenas reached through host syscalls — could be touched concurrently. Rather than
lock every structure, apsim borrows CPython's discipline: a single **global
interpreter lock**. Exactly one host thread interprets guest code at any instant
— the one holding the GIL. A thread holds the GIL while it touches guest memory,
the fd table, or any shared simulator state, and drops it **only** while parked
or blocked in a host syscall on the guest's behalf. That single serialization
keeps the interpreter's own data race-free without per-structure locks.

The predecessor was a *cooperative green-thread scheduler*: one `R[]` register
bank swapped between LWPs at instruction boundaries. Its fatal defect was
structural, not a bug — **it could not let a sibling run across a blocking host
syscall.** When one green LWP issued a host `read` on an empty pipe, the single
host thread blocked in the kernel and every other green LWP, including the only
one that could ever write the pipe, was frozen with it. The concrete symptom that
forced the rewrite was driving a real multithreaded `gdb`: its worker and main
threads deadlocked, and `gdb`'s `starti`/`stepi` hung while `run` (which did not
cross the boundary the same way) worked (see the `README.md` narratives "*Trying
to drive a real gdb, and the single-LWP wall*" and "*gdb starti/stepi — solved*").

With real host threads the deadlock is impossible: a thread blocked in the kernel
is **not holding the GIL** (it dropped it on the way in), so a sibling acquires
the GIL and runs. The probe `tests/lwppipe.s` pins exactly this — one LWP blocks
in a host `read` on an empty pipe while its sibling is the only thread that can
fill it — a guaranteed deadlock in the old model that passes here.

---

## 2. Where the state lives

### 2.1 `struct glwp`

```c
struct glwp {
    int      lid, state;      /* guest lwpid; LWP_FREE/RUN/PARK/ZOMB */
    int      unpark;          /* unpark token: an unpark arrived before the park */
    int64_t  deadline;        /* timed-park absolute wake (ms, CLOCK_MONOTONIC); -1 = none */
    int      detached;        /* LWP_DETACHED: exit frees the slot, no zombie */
    int      waitlid;         /* _lwp_wait target lid (0=any, -1=plain park) */
    uint32_t waitdep;         /* _lwp_wait &departed: where to store the reaped lid */
    int      wake_err;        /* park/wait result handed to the sleeping thread (0/EINTR/ETIMEDOUT) */
    volatile sig_atomic_t tpending[32]; /* thread-directed pending signals (_lwp_kill) */
    pthread_t th;             /* the host thread running this LWP */
    pthread_cond_t cond;      /* signalled to wake this LWP (unpark / wait-done / poke) */
    uint32_t start_R[16];     /* one-shot: initial machine context a new thread */
    int      start_cc[4];     /*   copies into its TLS before interpreting */
    uint32_t start_priv, start_sigmask;
};
```

The table is `struct glwp Lwp[NLWP]` (`NLWP == 64`). States: `LWP_FREE = 0` (unused),
`LWP_RUN = 1` (live host thread), `LWP_PARK = 2` (asleep on `cond`), `LWP_ZOMB = 3`
(exited, awaiting `_lwp_wait`). `Cur` is the `_Thread_local` pointer to the running
thread's slot; `LidNext` the monotonic lwpid allocator; `Nlwp` the live LWP count
(read to gate the GIL fast paths).

### 2.2 The two serializers — keep them distinct

This is the single most important thing to hold in your head when touching this
code. There are **two** different mutual-exclusion mechanisms protecting
different things:

1. **The GIL** — a *logical* lock represented by the flag `Gil_held`. Holding it
   means "I am the one thread allowed to interpret guest code and touch shared
   simulator state." The GIL holder does **not** hold any pthread mutex while it
   interprets; `Gil_held` is just a flag. Because only the GIL holder runs guest
   code, **only the GIL holder ever issues** `_lwp_create` / `_lwp_park` /
   `_lwp_unpark` / `_lwp_wait` / `_lwp_exit` / `_lwp_kill` — so there is never a
   *guest-driven* concurrent mutation of two LWPs' scheduling fields; the issuer
   is, by construction, the sole interpreter.

2. **`Gil_mtx`** — a real `pthread_mutex_t`, held only in short critical
   sections. It guards the GIL's own words (`Gil_held`, `Gil_want`, `Gil_gen`)
   during acquire/release, **and** it is the condvar mutex for both `Gil_cond`
   *and every per-LWP `glwp.cond`*. That second role is the subtle one: a parked
   thread sleeps inside `pthread_cond_[timed]wait(&Cur->cond, &Gil_mtx, …)`. To
   wake it without a lost wakeup, a waker must (a) hold `Gil_mtx`, (b) mutate the
   predicate (`state`, `unpark`, `wake_err`, …), and (c) signal `cond` — all
   inside the same `Gil_mtx` critical section. That is exactly what
   `lwp_unpark_lid`, `lwp_wake_waiters`, and `lwp_poke` do.

The reason both exist: a **parked** thread has dropped the GIL (so a sibling is
interpreting and can legitimately issue the unpark) but is asleep on a condvar,
which the GIL cannot wake — only `Gil_mtx` + the condvar can. So the GIL
serializes *running interpreters* while `Gil_mtx` provides the *condvar predicate
protection* between a sleeping target and its waker. Every per-LWP `cond` uses
`Gil_mtx`; there is no per-LWP mutex. The condvars use a monotonic clock
(`Cond_attr`, set in `lwp_main_init` via `pthread_condattr_setclock`, helper
`lwp_cond_init`), so timed-park deadlines — absolute ms from
`apsim_lwp.c:lwp_now_ms` — are immune to wall-clock steps.

---

## 3. The GIL primitives (`apsim_lwp.c`)

```c
pthread_mutex_t Gil_mtx  = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t  Gil_cond = PTHREAD_COND_INITIALIZER;
int  Gil_held = 0;   /* a thread currently holds the GIL */
int  Gil_want = 0;   /* threads blocked trying to take it */
unsigned long Gil_gen = 0; /* bumped on every acquire (hand-off proof) */
```

`Gil_want` counts threads currently blocked in an acquire loop (in `gil_take` and
in the `gil_yield` / `lwp_park_wait` re-acquires); it is the signal `gil_yield`
uses to decide whether a hand-off is even needed.

### 3.1 `gil_take` / `gil_drop` — raw acquire/release

`gil_take` locks `Gil_mtx`, waits (counted in `Gil_want`) until `Gil_held == 0`,
sets `Gil_held = 1`, **bumps `Gil_gen`**, broadcasts `Gil_cond`, unlocks — the
generation bump on every acquire is what makes the §3.3 hand-off provable.
`gil_drop` locks `Gil_mtx`, clears `Gil_held`, broadcasts, unlocks — a broadcast,
not a signal, because several waiter classes share `Gil_cond` and only one wins
the `while (Gil_held)` race; the losers re-block.

### 3.2 `gil_block_enter` / `gil_block_leave` — around a blocking host call

```c
void gil_block_enter(void) { if (Nlwp > 1) gil_drop(); }
void gil_block_leave(void) { if (Nlwp > 1) gil_take(); }
```

These bracket any host call that may block indefinitely on the guest's behalf, so
siblings run meanwhile. There are ~19 such sites across `apsim_syscall.c` (plus
`apsim_signal.c:pt_wait`, `sig_suspend`): `read`/`write`/`readv`/`writev`,
`select`/`poll`, `wait*` (via `blk_waitpid`), `connect`/`accept`/`recv*`,
`nanosleep`/`pause`/`sigsuspend`, `flock`, `msgrcv`/`msgsnd`, the ptrace-channel
`poll`. The pattern is always `gil_block_enter(); r = host_call(); se = errno;
gil_block_leave(); errno = se;` — capture `errno` **before** re-taking the GIL,
because `gil_take` runs pthread code that may clobber it (`blk_waitpid` is the
canonical wrapper).

**The fast path is load-bearing.** When `Nlwp == 1` both functions are no-ops, so
the entire single-threaded corpus pays *nothing* — no lock, no drop, no re-take.
Only a genuinely multithreaded guest ever contends the GIL.

A caught host signal interrupts the blocking call with `EINTR`; the generic
ERESTART filter in the syscall coordinator ([04](04-syscalls.md)) then either
re-issues the call transparently or lets the signal be delivered — the same path
a `WAKESIG` poke (§7) uses to force a blocked target back to a boundary.

### 3.3 `gil_yield` — the preemption hand-off and its generation-counter proof

A CPU-bound LWP that never blocks would hold the GIL forever and starve its
siblings, so the interpreter *voluntarily* hands it off at a periodic preemption
tick (§3.4). The hand-off must guarantee forward progress: a naive "drop then
re-take" would let the yielding thread immediately re-win the GIL (it is also
woken by its own broadcast), starving the very sibling it meant to run.
`gil_yield` prevents that by **waiting until the generation counter proves a
different thread actually acquired the GIL** before it competes again:

```c
void gil_yield(void)
{
    pthread_mutex_lock(&Gil_mtx);

    if (Gil_want) {                 /* someone is blocked waiting: hand off */
        unsigned long g = Gil_gen;  /* remember the current acquire generation */

        Gil_held = 0;
        pthread_cond_broadcast(&Gil_cond);   /* release; a waiter will wake */

        while (Gil_gen == g)                 /* PROOF: block until the gen advances, */
            pthread_cond_wait(&Gil_cond, &Gil_mtx); /* i.e. someone else did gil_take */

        while (Gil_held) {          /* now compete normally to get it back */
            Gil_want++;
            pthread_cond_wait(&Gil_cond, &Gil_mtx);
            Gil_want--;
        }
        Gil_held = 1;
        Gil_gen++;
        pthread_cond_broadcast(&Gil_cond);
    }

    pthread_mutex_unlock(&Gil_mtx);
}
```

Walk it through. The yielder captures `g = Gil_gen`, drops the GIL, and
broadcasts. A thread blocked in some acquire loop wakes, sees `Gil_held == 0`,
sets `Gil_held = 1` and does `Gil_gen++` (now `g + 1`), broadcasts. The yielder's
`while (Gil_gen == g)` now sees the generation advanced — *proof that a distinct
thread took the GIL* — and falls through to the ordinary re-acquire loop, where it
blocks (`Gil_held` is now 1) until that thread later drops. The yielder cannot
re-acquire until a sibling has genuinely run and released, so no CPU-bound LWP
starves the others. If `Gil_want == 0` (nobody waiting) `gil_yield` is just a
lock/unlock — the hand-off is skipped entirely.

### 3.4 `PREEMPT_SLICE` / `PreemptCtr` and the tick in `exec`

```c
#define PREEMPT_SLICE 20000                 /* instructions between hand-off checks */
_Thread_local int PreemptCtr = PREEMPT_SLICE;
```

At the top of every iteration of `apsim_core.c:exec`:

```c
if (--PreemptCtr <= 0) {           /* preemption point */
    PreemptCtr = PREEMPT_SLICE;
    if (Nlwp > 1)
        gil_yield();               /* hand the GIL to a waiting sibling */
}
```

Design notes baked into that block: the slice is deliberately **small** (20 000
instructions) so a freshly created second LWP begins getting turns within one
slice rather than after a long CPU burst — latency, not throughput, drives the
choice. `gil_yield` is a no-op when nobody is waiting, so the single-LWP case
pays only the (thread-local) `--PreemptCtr` decrement and branch, no lock — the
effective slice for a lone LWP is "astronomically large" because the yield never fires.

The GIL is taken **before** `exec` runs, never inside it: LWP 1 takes it in
`apsim.c:main` (`gil_take(); exec();`), and every spawned LWP takes it at the end
of `lwp_thread_main`. So `exec` always runs holding the GIL and only ever *hands
it off* (via `gil_yield`) or *drops it* (via the block/park wrappers), never
bootstraps it. Immediately after the preemption tick comes the rest of the
boundary — the `SIG_RET_MAGIC` sentinel check and `if (SigRaised) deliver_signals()`
(§7.4, [05](05-signals.md)).

---

## 4. The LWP table and lifecycle

### 4.1 Lookup and allocation

- `apsim_lwp.c:lwp_by_lid(lid)` — linear scan of `Lwp[]` for a live
  (`state != LWP_FREE`) slot with matching `lid`.
- `apsim_lwp.c:lwp_alloc` — called **under the GIL**; finds the first `LWP_FREE`
  slot, zeroes it, assigns `lid = LidNext++`, initializes `deadline = -1`,
  `waitlid = -1`, and its condvar. Returns `0` (→ `EAGAIN`) if all slots are used.

Both are safe without `Gil_mtx` *only because* they run under the GIL, so no
sibling is concurrently mutating `Lwp[]` from guest code. A waker path that runs
while the GIL holder interprets (e.g. `lwp_poke`) must still take `Gil_mtx` (§2.2).

### 4.2 `lwp_main_init` — adopt the running thread as LWP 1

`apsim_lwp.c:lwp_main_init` is idempotent (returns at once if `Cur` is set). On
first call it sets up `Cond_attr` for monotonic condvars, wires `Lwp[0]` as lid 1
in state `LWP_RUN` with `th = pthread_self()`, points `Cur` at it, and sets
`Nlwp = 1`, `LidNext = 2`. Every `_lwp_*` syscall case calls it first, so a guest
that reaches for threads finds LWP 1 already adopted whichever LWP call it makes
first. (LWP 1 is adopted lazily — a purely single-threaded guest never calls
`lwp_main_init` and never allocates the machinery.)

### 4.3 `_lwp_create` → `lwp_thread_main`

`apsim_syscall.c` case 309, `_lwp_create(ucontext, flags, &new_lwp)`:

1. `lwp_main_init()`, then `lwp_alloc()` for a fresh slot (`EAGAIN` if none).
2. Unpack the guest `ucontext` machine state at `ucp + 36` (gregs: r0–r11, then
   ap/fp/sp/pc, then psl) into the slot's **`start_R[]` / `start_cc[]`** — this is
   the one-shot handoff area, not live registers.
3. If the ucontext flags carry `_UC_TLSBASE` (`0x00080000`), pop the TLS pointer
   from `[sp]` into `start_priv` and advance `start_R[SP]` by 4, mirroring
   NetBSD's `cpu_setmcontext`.
4. `start_sigmask = Gsigmask` (the child inherits the creator's mask);
   `detached = (flags & 1)` (`LWP_DETACHED`); `state = LWP_RUN`; `Nlwp++`; write
   the new lid back through `&new_lwp`.
5. `pthread_create(&l->th, 0, lwp_thread_main, l)`. On failure, roll back
   (`state = LWP_FREE`, `Nlwp--`, `EAGAIN`). On success `pthread_detach(l->th)` —
   the host thread is never joined; the LWP lifecycle is tracked entirely through
   the `glwp` state machine.

The new host thread enters `apsim_lwp.c:lwp_thread_main`:

```c
void *lwp_thread_main(void *arg)
{
    struct glwp *l = arg;
    for (i = 0; i < 16; i++) R[i] = l->start_R[i];   /* start ctx -> MY TLS */
    CC_N = l->start_cc[0]; CC_Z = l->start_cc[1];
    CC_V = l->start_cc[2]; CC_C = l->start_cc[3];
    NB_lwp_private = l->start_priv;
    Gsigmask       = l->start_sigmask;
    Cur = l;
    gil_take();          /* only now may it interpret */
    exec();              /* never returns; _lwp_exit ends the thread */
    return 0;
}
```

Note the ordering: it populates its own TLS from `start_*` *before* taking the GIL,
then interprets. `exec` never returns here — `_lwp_exit` ends the thread via `pthread_exit`.

### 4.4 `_lwp_exit`

`apsim_syscall.c` case 310, running under the GIL. If `Nlwp <= 1` this is the last
LWP: `exit(0)` — the whole process exits, as NetBSD's last-LWP exit does.
Otherwise `Nlwp--`; set state to `LWP_FREE` if detached, else `LWP_ZOMB` (so a
joiner can reap it); `lwp_wake_waiters(Cur->lid)` to release any `_lwp_wait`
blockers; `gil_drop()`; `pthread_exit(0)`. Dropping the GIL *before*
`pthread_exit` is essential — the thread must not carry the GIL into oblivion, or
every sibling deadlocks.

---

## 5. Park / unpark / wait

libpthread builds its mutexes, condvars, and thread joins on the kernel's
park/unpark futex-equivalent; apsim implements it directly on the per-LWP condvar.

### 5.1 `lwp_park_wait` — the common blocking core

`apsim_lwp.c:lwp_park_wait` is entered holding the GIL and returns holding it,
yielding `0` on a clean unpark / wait-satisfied or an errno (`ETIMEDOUT`,
`EINTR`) otherwise. Its structure:

```c
pthread_mutex_lock(&Gil_mtx);
Gil_held = 0; pthread_cond_broadcast(&Gil_cond);   /* release the GIL atomically with sleeping */
for (;;) {
    if (Cur->state != LWP_PARK) { err = Cur->wake_err; break; }  /* unparked / wait done */
    if (sig_deliverable_here())  { Cur->state = LWP_RUN; err = EINTR; break; }
    now = lwp_now_ms(); wake = now + 50;            /* 50 ms poll cap */
    if (Cur->deadline >= 0) {
        if (Cur->deadline <= now) { Cur->state = LWP_RUN; err = ETIMEDOUT; break; }
        if (Cur->deadline < wake) wake = Cur->deadline;
    }
    ts = ms_to_timespec(wake);
    pthread_cond_timedwait(&Cur->cond, &Gil_mtx, &ts);
}
while (Gil_held) { Gil_want++; pthread_cond_wait(&Gil_cond, &Gil_mtx); Gil_want--; }
Gil_held = 1; Gil_gen++; pthread_cond_broadcast(&Gil_cond);   /* re-take the GIL */
pthread_mutex_unlock(&Gil_mtx);
return err;
```

Two things are critical:

- **Releasing the GIL and sleeping are atomic under `Gil_mtx`.** The function
  clears `Gil_held` and broadcasts *while holding `Gil_mtx`*, then loops into
  `pthread_cond_timedwait(&Cur->cond, &Gil_mtx, …)`, which atomically releases
  `Gil_mtx` and sleeps. Because a waker must also hold `Gil_mtx` to change
  `Cur->state` and signal `Cur->cond`, no wake is lost: either the waker's
  mutation lands before the sleeper re-checks the predicate at the top of the
  loop, or the sleeper is already asleep and the condvar signal wakes it.
- **The 50 ms poll cap exists because async signal handlers cannot signal a
  condvar.** The host catcher (`on_host_signal`, [05](05-signals.md)) runs in
  async-signal context and may set `Pending[]`/`SigRaised`, but must not touch a
  pthread condvar, so it cannot wake a parked LWP directly. Capping each sleep at
  50 ms means the loop re-evaluates `sig_deliverable_here()` at least that often,
  so **even an all-parked process still wakes to deliver a signal** within the
  bound; a parked LWP that finds one deliverable returns `EINTR` and lets its
  `exec` loop deliver it.

`sig_deliverable_here` (`apsim_lwp.c`) is "is a signal pending *and unblocked on
THIS LWP* right now": with `SigRaised` set, scan `s = 1..31` skipping any masked
by `Gsigmask`, and return true if `Pending[s]` (process-directed) **or**
`Cur->tpending[s]` (thread-directed) is set.

### 5.2 `_lwp_park` and the `___lwp_park60` argument layouts

`apsim_syscall.c` handles three syscall numbers for park — 320 (classic
`_lwp_park`), 434, and 478 (`___lwp_park60`) — differing only in where the
`timespec` and the `unpark` lid sit and how wide the `timespec` is:

| code | timespec arg | unpark arg | nsec offset in ts |
|------|--------------|------------|-------------------|
| 478 (`___lwp_park60`) | arg2 | arg3 | ts+8 (64-bit `time_t`) |
| 434 | arg0 | arg1 | ts+8 (64-bit `time_t`) |
| 320 | arg0 | arg1 | ts+4 (32-bit `time_t`) |

In every form the seconds field is read as the low 32 bits at `r32(tsp)`; the
timeout is converted to a relative `ms` (`-1` when `tsp == 0`, i.e. an untimed
park). The case then:

1. If the `unpark` arg is nonzero, `lwp_unpark_lid(unpark)` — **a park may unpark
   another LWP in the same call** (the wake half of libpthread's condvar handoff).
2. If `Cur->unpark` is already set (a token left by an earlier unpark, §5.3),
   consume it (`Cur->unpark = 0`) and return `0` immediately — no sleep.
3. Otherwise set `Cur->state = LWP_PARK`, `Cur->waitlid = -1`,
   `Cur->deadline = (ms >= 0) ? lwp_now_ms() + ms : -1`, and call `lwp_park_wait()`.
   Its return is the syscall result: `EINTR` flows through the ERESTART filter (the
   park re-issues or the signal is delivered); `ETIMEDOUT` and `0` go to the guest.

### 5.3 `_lwp_unpark`, `_lwp_unpark_all`, and the token

`apsim_lwp.c:lwp_unpark_lid(lid)` finds the target and, under `Gil_mtx`:

```c
if (t->state == LWP_PARK && t->waitlid < 0) {   /* genuinely parked (not in _lwp_wait) */
    t->state = LWP_RUN; t->wake_err = 0;
    pthread_cond_signal(&t->cond);
}
else
    t->unpark = 1;                               /* leave a token: next park returns at once */
```

The token (`unpark`) closes the classic wake-before-wait race: an unpark that
arrives *before* the target parks is remembered, and the target's next
`_lwp_park` consumes it and returns without sleeping (§5.2 step 2). The
`waitlid < 0` guard distinguishes a plain park (`waitlid == -1`) from an
`_lwp_wait` park (`waitlid >= 0`), so an unpark cannot spuriously satisfy a thread
blocked in `_lwp_wait`.

`_lwp_unpark(lwp, hint)` (case 321) is one `lwp_unpark_lid`; `_lwp_unpark_all(targets,
n, hint)` (case 322) reads up to `n` (capped at 1024) lids and `lwp_unpark_lid`s
each, returning `n`.

### 5.4 `_lwp_wait` and `lwp_wake_waiters`

`apsim_syscall.c` case 312, `_lwp_wait(lid, &departed)` — reap or await a departed
LWP. It first scans for an existing `LWP_ZOMB` slot matching `lid` (or any, if
`lid == 0`); if found, it writes that lid through `&departed`, frees the slot, and
returns `0`. If a specific `lid` was requested but no live LWP has it, `ESRCH`.
Otherwise it parks: `state = LWP_PARK`, `deadline = -1` (untimed), `waitlid = lid`,
`waitdep = &departed`, then `lwp_park_wait()`.

The wake side is `apsim_lwp.c:lwp_wake_waiters(dead_lid)`, called from `_lwp_exit`
under `Gil_mtx`. It scans for parked LWPs whose `waitlid` matches (`0` = "any", or
exactly `dead_lid`), writes `dead_lid` through their `waitdep`, sets them
`LWP_RUN` with `wake_err = 0` and `waitlid = -1`, and signals their `cond`. The
departed-lid write happens **in the waker** under `Gil_mtx`, so the woken thread
finds `*departed` already populated on return.

---

## 6. Multithreaded fork

`fork()` (`apsim_syscall.c` cases 2/66/282) is a *real* host `fork` — the guest's
process model is real host processes ([07](07-process-loading.md)). But POSIX
`fork` duplicates **only the calling thread**: the child comes up with one host
thread yet inherits the parent's entire `Lwp[]` table listing siblings that do
not exist in it, plus a `Gil_mtx`/`Gil_cond` and `Gil_held` flag frozen in
whatever state the now-vanished siblings left them.

The fork case captures `mt = (Nlwp > 1)` **before** forking, and in the child, if
`mt`, calls `apsim_lwp.c:lwp_fork_child_reset` before doing anything else:

```c
void lwp_fork_child_reset(void)
{
    struct glwp keep = *Cur;               /* preserve this thread's bookkeeping */
    pthread_mutex_init(&Gil_mtx, 0);       /* fresh lock/condvar — the old ones are poisoned */
    pthread_cond_init(&Gil_cond, 0);
    Gil_held = 1; Gil_want = 0; Gil_gen = 0;   /* the surviving thread already "holds" it */
    for (i = 0; i < NLWP; i++) Lwp[i].state = LWP_FREE;  /* drop the phantom siblings */
    Lwp[0] = keep;                         /* rebuild as the sole LWP, lid 1 */
    Lwp[0].lid = 1; Lwp[0].state = LWP_RUN;
    Lwp[0].deadline = -1; Lwp[0].waitlid = -1;
    Lwp[0].unpark = 0; Lwp[0].detached = 0;
    Lwp[0].th = pthread_self();
    lwp_cond_init(&Lwp[0].cond);
    Cur = &Lwp[0]; Nlwp = 1; LidNext = 2;
}
```

The child's world becomes exactly a fresh single-LWP process: one LWP (this
thread, keeping its own TLS CPU context), a brand-new GIL it already holds, an
empty table. `keep` preserves the surviving thread's own `glwp` scheduling
fields; everything else is reset.

Why this is safe with respect to the vanished siblings: **every apsim touch of
shared state happens under the GIL**, so at the instant of `fork` no sibling can
be mid-`malloc`, mid-guest-memory-write, or mid-table-update — each is
necessarily blocked in a kernel call or asleep in a condvar wait, both with the
GIL dropped, neither leaving apsim's invariants half-updated. The child can
therefore discard the inherited `Gil_mtx`/`Gil_cond` (possibly locked by a
vanished thread — undefined to unlock) and start clean. (The fork child also
resets the ptrace tracer state and reopens its trace file; see
[09 — ptrace](09-ptrace.md) and [07](07-process-loading.md).)

---

## 7. Per-LWP signal routing

This composes with the general signal machinery in [05 — Signals](05-signals.md);
here we cover only the LWP-directed pieces. The governing rule is POSIX's: masks
are per-thread and a thread-directed signal is delivered to *its* thread.

### 7.1 Per-LWP masks and pending sets

`Gsigmask` (the blocked mask) is already `_Thread_local`, so masking is per-LWP
for free. Pending signals come in two flavours, both `volatile sig_atomic_t`:
`Pending[32]` — **process-directed**, set by the host catcher `on_host_signal`,
deliverable by any LWP whose mask leaves it unblocked; and `Cur->tpending[32]`
(in `glwp`) — **thread-directed**, set by `_lwp_kill` / guest `pthread_kill`,
delivered only by the target LWP. `SigRaised` is the cheap "something may be
deliverable" gate checked in `exec`.

### 7.2 `_lwp_kill` — set-and-poke

`apsim_syscall.c` case 318, `_lwp_kill(lwp, sig)` (guest signal number `sig`,
validated `0..31`; `sig == 0` is an existence check; `lwp <= 0` targets the
caller):

```c
t = (tl <= 0) ? Cur : lwp_by_lid(tl);   /* ESRCH if no such LWP */
t->tpending[gs] = 1;                     /* thread-directed pending, guest numbering */
SigRaised = 1;                           /* so deliver_signals runs at the boundary */
lwp_poke(t);                             /* rouse t if parked or blocked in a syscall */
```

The signal lands in the *target's* `tpending[]` (guest numbering, so
`deliver_signals` finds it under the target's own mask).

### 7.3 `lwp_poke` and `WAKESIG` — rouse a target to a delivery boundary

`apsim_lwp.c:lwp_poke(t)` is called holding the GIL, so the target is **not**
running guest code — it is in exactly one of three states, all covered:

```c
void lwp_poke(struct glwp *t)
{
    if (t == Cur) return;               /* self: we deliver at our own next boundary */
    pthread_mutex_lock(&Gil_mtx);
    if (t->state == LWP_PARK) {         /* (a) parked: condvar-wake it with EINTR */
        t->state = LWP_RUN; t->wake_err = EINTR;
        pthread_cond_signal(&t->cond);
    }
    pthread_mutex_unlock(&Gil_mtx);
    pthread_kill(t->th, WAKESIG);       /* (b) blocked in a host syscall: EINTR it */
}
```

The three cases:

- **(a) Parked** — woken via its condvar with `wake_err = EINTR`, so
  `lwp_park_wait` returns `EINTR` and the target's `exec` loop runs
  `deliver_signals`.
- **(b) Blocked in a host syscall** — `pthread_kill(t->th, WAKESIG)` delivers a
  real host signal to *that specific host thread*, interrupting the syscall with
  `EINTR`. `WAKESIG` is `SIGRTMIN + 2`; its handler `on_wake_signal` does
  **nothing** — the interruption itself is the point — and it is installed
  **without `SA_RESTART`** (see `install_signal_handlers`), so the call genuinely
  returns `EINTR` rather than silently restarting. The target then re-takes the
  GIL in `gil_block_leave`, hits the ERESTART filter, and delivers.
- **(c) Waiting for the GIL** — nothing to do; the target will run
  `deliver_signals` the moment it next acquires the GIL.

**No lost wakeup**, even for a target that parks *right after* the poke: `lwp_poke`
mutates `t->state` under `Gil_mtx`, and `lwp_park_wait` re-checks
`sig_deliverable_here()` under `Gil_mtx` at the top of its loop. Since `tpending[]`
(a `volatile sig_atomic_t`) is written before the poke, and both that write's
release and the target's predicate re-check are serialized through `Gil_mtx`, a
target that transitions to `LWP_PARK` after the poke's `pthread_kill` still
observes its pending signal and returns `EINTR` on the first predicate check.

### 7.4 Composition with delivery-between-instructions

`apsim_lwp.c:deliver_signals` runs at the `exec` boundary when `SigRaised` is set.
Its ordering:

1. **Thread-directed first** — scan `Cur->tpending[s]` for `s = 1..31`; skip any
   blocked by `Gsigmask` (left pending for *this* LWP); deliver the first
   unblocked one (`deliver_one`, or `trace_stop` under a debugger), clear it,
   return.
2. **Process-directed next** — same scan over `Pending[s]`; a signal blocked here
   is *left set* so a **sibling** whose mask leaves it unblocked can take it.
3. **Keep the gate hot** — after delivering (or if nothing was deliverable here),
   `sigs_pending_any()` re-raises `SigRaised` if anything is still pending anywhere
   (process- or any-LWP thread-directed). This stops the "two signals arrive
   together, the second orphaned" bug — the gate stays raised until *some* LWP
   consumes each one.

`apsim_lwp.c:sigs_pending_any` is the process-wide version of the check — any
`Pending[s]`, or any `tpending[s]` on any non-free LWP — called under the GIL so
reading `Lwp[]` is safe.

The end-to-end path for `_lwp_kill(target, sig)` is therefore: the caller (GIL
holder) sets `target->tpending[sig]`, raises `SigRaised`, and pokes → target is
roused to an instruction boundary (park-EINTR, syscall-EINTR, or GIL-acquire) →
its `exec` sees `SigRaised` → `deliver_signals` finds the thread-directed signal
in *its* `tpending` and delivers it under *its* mask. A process-directed signal
blocked in the running LWP is instead taken by whichever sibling leaves it
unblocked (probes `tests/lwpkill.s`, `tests/lwpwake.s`, §9).

---

## 8. The lock protocol, restated for a maintainer

Invariants to preserve when you touch this code:

1. **Only the GIL holder interprets guest code and issues `_lwp_*` operations**, so
   all guest-driven mutation of `Lwp[]`, `Nlwp`, `LidNext`, the fd table, guest
   memory, and the signal tables happens under the GIL. Do not touch these from a
   non-GIL context except through a `Gil_mtx` critical section.
2. **`Gil_mtx` is the mutex for `Gil_cond` and every `glwp.cond`.** Any wake of a
   parked LWP must hold `Gil_mtx` across "mutate predicate + signal cond"; the
   predicate fields are `state`/`unpark`/`wake_err`/`deadline`/`waitlid`/`waitdep`.
   `lwp_unpark_lid`, `lwp_wake_waiters`, and `lwp_poke` are the only correct templates.
3. **A thread must drop the GIL before it can block.** `gil_block_enter` and
   `lwp_park_wait` release `Gil_held` before sleeping; `_lwp_exit` drops it before
   `pthread_exit`. Blocking while holding the GIL deadlocks the process.
4. **`Gil_gen` is bumped on every acquire** (`gil_take`, and the `gil_yield` /
   `lwp_park_wait` re-takes); `gil_yield` relies on it to prove a hand-off. Never
   set `Gil_held = 1` without bumping `Gil_gen`. And capture `errno` before
   `gil_block_leave`, since `gil_take` runs pthread code that may clobber it.
5. **Cross-thread flags are `volatile sig_atomic_t`** (`Pending[]`, `tpending[]`,
   `SigRaised`): written by async host catchers and by pokers, read at the `exec`
   boundary; visibility rests on `Gil_mtx` (poke/park rendezvous) plus the type.
6. **The single-LWP fast paths must stay free** — `gil_block_enter/leave` and the
   preemption `gil_yield` are gated on `Nlwp > 1`; the non-threaded corpus pays nothing.

---

## 9. Diagnostics

`APSIM_LWPDBG` (the global `LwpDbg`, set in `apsim.c`) enables the `LDBG(...)`
macro (defined in `apsim_signal.c`), which prefixes each line with
`[lwp pid=<pid>]` and writes to stderr. It traces the LWP / fork / ptrace
lifecycle:

- `thread start lid=%d` — a spawned host thread entering `lwp_thread_main`.
- `create lid=%d Nlwp=%d` / `exit lid=%d Nlwp=%d` — `_lwp_create` / `_lwp_exit`.
- `fork child (mt=%d) Nlwp=%d` — a fork child, noting whether the parent was
  multithreaded (and thus whether `lwp_fork_child_reset` ran).
- The ptrace-channel `trace_stop` / `pt_wait` events (see [09](09-ptrace.md)).

`APSIM_LWPDBG` also keeps alive the "small-read backtrace" diagnostic that cracked
the `gdb starti`/`stepi` hang — a guest-stack walk through the VAX frame chain at
a blocking `read`, symbolized against `nm` of the traced binary (see the
`README.md` narrative) — retained as a permanent probe into the class of
blocking-boundary bug this subsystem exists to make tractable.

The behavioural probes that regression-guard the model (all run under
`APSIM_KERNEL=netbsd`, which forces the NetBSD ABI onto a hand-assembled a.out):

- `tests/lwp.s` — worker writes shared memory, exits, main reaps: proves the shared address space.
- `tests/lwppark.s` — a five-round park/unpark ping-pong.
- `tests/lwppipe.s` — one LWP blocks in a host `read` on an empty pipe while its
  sibling is the only thread that can fill it (the old scheduler's deadlock, §1.3).
- `tests/lwpstress.s` — the ping-pong at 200 000 rounds: a single lost wakeup
  deadlocks the pair, so passing proves the condvar rendezvous is race-free under
  real concurrency (`Gil_mtx` serializes the park predicate check against the unpark).
- `tests/lwpkill.s` / `tests/lwpwake.s` — the per-LWP signal-routing probes of §7.4.

Continue with [07 — Process loading and startup](07-process-loading.md).
