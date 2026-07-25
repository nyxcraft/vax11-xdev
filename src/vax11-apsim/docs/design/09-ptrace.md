# 09 — The cooperative ptrace channel

How one guest process debugs another — a guest `gdb` stopping, inspecting, and
single-stepping a guest inferior — without the host kernel ever `ptrace`-ing the
in-process guest. This is the opt-in `APSIM_PTRACE` feature. Read
[00 — Overview](00-overview.md), [04 — System calls](04-syscalls.md) (the `wait`
family), and [05 — Signals](05-signals.md) first; single-step leans on
[01 — The guest machine](01-guest-machine.md), and the poll-and-park scheduling
shares the model in [06 — LWPs, the GIL, and threading](06-lwp-gil-threads.md).

The code is entirely in `apsim_signal.c` (the `pt_*`, `trace_stop`, `PtInjectSig`,
`TraceStep` machinery), with the two syscall entry points — `ptrace(2)` and the
`wait` family — in `apsim_syscall.c` and `struct tracee` in `apsim.h`. The
self-tracing acceptance probe is `tests/ptrace.s`; a real NetBSD `gdb 11`
end-to-end run is gated behind `NBGDB=` in `tests/netbsd/rescue.sh`.

---

## 1. The problem, and why a cooperative channel

On a real Unix, `ptrace(2)` is a **kernel service**. The tracer and tracee are
separate processes in separate address spaces, and the kernel is the trusted
third party that sits between them: it stops the tracee, holds it stopped and
inspectable, copies words across the address-space boundary on `PT_READ`/
`PT_WRITE`, reads and writes the tracee's saved register block on `PT_GETREGS`/
`PT_SETREGS`, arms the CPU's trace-trap bit for single-step, and delivers the
stop to the tracer as a `wait()` return with `WIFSTOPPED` true.

apsim runs each guest process as a host process — guest `fork` is a real host
`fork` (`apsim_syscall.c:do_syscall` cases 2/66/282). But the guest's own
`ptrace` **cannot** be implemented by having the host kernel `ptrace` the guest
host process, because the thing a guest debugger wants to see does not exist at
the host level:

- The tracee's "registers" are the `R[]` array (plus the packed condition codes)
  of a *different* apsim process — `__thread` C variables, not a hardware
  register file the host kernel can read.
- The tracee's "memory" is that apsim's own page table (its `calloc`'d guest
  pages), addressed by *guest* virtual address, not by any host VA the host
  `ptrace` could reach.
- "Single-step one instruction" means one *guest* VAX instruction, an
  interpreter-loop concept with no host-CPU trace bit behind it.

So the hard/easy split inverts. What is hard in a real kernel — cross-address-
space access and hardware single-step — is **trivial in an interpreter**: the
tracee reads and writes its *own* `R[]` and its *own* pages with the same
`r32`/`w32`/`guest_read`/`guest_write` the interpreter already uses, and
single-step is a one-shot flag checked at the bottom of the instruction loop.
What is trivial in a kernel — *servicing a stopped process* — is the one thing
apsim must build, because a host-stopped process cannot run code to answer
anything.

The answer is a **cooperative debug channel**. A traced guest process never
host-stops. On a trace event it *parks inside apsim*, serving a small control
socket, and does the register/memory/step work on itself on behalf of the
tracer — exactly as a real kernel keeps a traced-stopped process inspectable,
the same shape `gdbserver` uses when debugger and target are different programs.
(See the wire-protocol block comment introducing the ptrace channel in
`apsim_signal.c`; the `PT_*` op-codes themselves are in `apsim.h`.)

### Two opt-in flags

The whole feature is gated so that with `APSIM_PTRACE` unset, every `wait` path
and signal path is byte-for-byte the pre-existing behaviour.

- **`Gptrace`** (`int Gptrace`, set from `APSIM_PTRACE`) — process-global: this
  apsim participates in the ptrace protocol at all. When zero, `ptrace(2)`
  returns `EINVAL` immediately (`apsim_syscall.c` case 26) and the `wait` cases
  never call `pt_wait` — the plain `blk_waitpid` path runs unchanged.
- **`Traced`** (`int Traced`) — per-process role flag: *this* process is a
  tracee. It is set to 1 when the process itself issues `PT_TRACE_ME`
  (`apsim_syscall.c` case 26, `req == PT_TRACE_ME`). Once set, every deliverable
  signal, exec-stop, and CPU fault routes through the park-and-serve loop instead
  of ordinary delivery. It is cleared on `PT_DETACH`, on `PT_KILL`, and
  defensively whenever the channel to the tracer breaks.

A single apsim can be *both* a tracer (of its children) and a tracee (of its
parent) at once; the two flags are independent. `APSIM_LWPDBG` (`int LwpDbg`, the
`LDBG()` macro) traces the LWP/fork/ptrace lifecycle to stderr — the primary
instrument for this subsystem.

---

## 2. The channel: rendezvous, tables, and wire protocol

### The listening socket and the abstract name

A tracer that is about to answer for its tracees needs an address they can find.
`apsim_signal.c:pt_listener` lazily creates one AF_UNIX `SOCK_STREAM` listening
socket, bound to an **abstract** name (leading NUL, so it lives in the abstract
namespace and leaves no filesystem node) built by `apsim_signal.c:pt_addr`:
`@apsim.pt.<pid>`, where `<pid>` is the tracer's own `getpid()`.

Keying the name on the tracer's pid lets many independent apsim tracers coexist
on one host. The listener is set `O_NONBLOCK` and reserved (see fd reservation
below). `pt_listener` is called on the first line of `pt_wait`, so the socket
exists as soon as a tracer first waits — exactly when a tracee that has just hit
a trace event needs to connect.

The tracee side is `apsim_signal.c:pt_connect_tracer`. It computes its tracer's
name from `getppid()` — the tracee's parent *is* its tracer, matching the real
`PT_TRACE_ME` model — and connects:

```c
for (tries = 0; tries < PT_CONNECT_TRIES; tries++) {   /* bounded, ~10 s */
    fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (connect(fd, ...) == 0) { PtToTracer = pt_reserve(fd); ...send HELLO...; return 0; }
    close(fd);
    if (getppid() != PtTracerPid) return -1;           /* tracer died -> give up */
    nanosleep(20 ms);
}
return -1;                                             /* tracer never listened */
```

The retry loop is deliberate: after `PT_TRACE_ME` the child may reach its first
trace event (its planted `bpt`, or the exec-stop) *before* the parent has called
`wait` and created its listener. Retrying here is the tracee "staying stopped"
until the tracer is ready — but bounded, and abandoned the moment the tracer
dies, so it can never spin forever (the lifecycle caveat below). On connect it
sends the authentication preamble (see *Authenticating a connection*).

### Authenticating a connection

The abstract name `@apsim.pt.<pid>` is *predictable* — any local process can
compute it and `connect`. Without a check, a connecting peer could send a forged
`{PT_MSG_STOP, pid, …}` and the tracer would register a **spoofed tracee** keyed
on a pid the peer chose, then answer `wait` and relay `PT_READ`/`WRITE`/`GETREGS`
against the impostor's socket. So a fresh connection is admitted only by
`apsim_signal.c:pt_admit`, which requires three independent things to line up:

1. **Same user** — `getsockopt(SO_PEERCRED)` gives the kernel's own view of the
   peer; `pt_admit` rejects any peer whose `uid` is not ours. A different user's
   process cannot masquerade as a tracee.
2. **A shared secret** — the peer must present a 64-bit `PtNonce` in its hello.
   The nonce is seeded once by `pt_seed_nonce` (from `getrandom`) in the *root*
   apsim, before any guest `fork`, so every descendant inherits the same value
   and an unrelated process — even one running as the same user that guesses the
   address — cannot know it. This is what ties a legitimate tracee to *our*
   process tree, which `getppid()`-based addressing alone does not prove.
3. **A truthful pid** — the pid the peer self-reports in the hello must equal the
   `SO_PEERCRED` pid the kernel reports. The verified pid (not the self-reported
   one) is what `tracee_alloc` records.

Both handshake reads on an unproven connection — the hello and the first STOP —
go through `apsim_signal.c:pt_read_timed` rather than the blocking `rdall` used
on the established channel, so a peer that connects and then stalls times out
(`PT_HELLO_MS`) instead of wedging the tracer's accept loop. Established-channel
reads stay blocking: after `pt_admit` both ends are authenticated copies of us
following the protocol, and a slow-but-legitimate tracee must not be dropped
mid-operation.

This authenticates the channel against *other local processes*; it is not a
guest-facing boundary (the tracer and tracee are cooperating apsim processes by
construction). It is exercised end-to-end only on the positive path by
`tests/ptrace.s` — which now flows through the full hello/nonce/`SO_PEERCRED`
handshake — because a deterministic external-attacker probe needs a purpose-built
multi-second tracer plus an abstract-socket connector racing its accept window,
the same multi-process-timing fragility that left the connect-retry backstop
(§5) without a dedicated probe.

### The tracee table (tracer side)

The tracer tracks its tracees in a fixed array:

```c
#define PT_TRACEES 16
struct tracee { int pid, fd, stopped, stopsig, stopcode, stepping; };
struct tracee Tracee[PT_TRACEES];
```

- `fd` — the accepted channel socket, or `-1` for a free slot (the liveness test).
- `pid` — the tracee's host/guest pid (they are the same; guest fork is host fork).
- `stopped` — 1 when a STOP has been received and not yet reported to `wait`.
- `stopsig` / `stopcode` — the guest signal number and `si_code` of the stop.
- `stepping` — sticky single-step armed by the NetBSD `PT_SETSTEP`/`PT_CLEARSTEP`.

Helpers: `apsim_signal.c:tracee_by_pid` (find a live slot by pid, used by every
tracer-side op), `apsim_signal.c:tracee_alloc` (claim a free slot on a new
connection), `apsim_signal.c:pt_ntracees` (count live slots — a genuine `ECHILD`
requires zero), and `apsim_signal.c:pt_init_tracer_state` (reset all slots to
`fd=-1`; also called in a fork child to drop an inherited table).

### Reserved internal fds

The channel sockets must not collide with the guest's own fd space, and must
survive the NetBSD `F_CLOSEM` fcntl. `apsim_signal.c:pt_reserve` dups each
channel fd to `>= 300` with `F_DUPFD_CLOEXEC` and records it in
`PtFd[PT_TRACEES + 2]`; `apsim_signal.c:pt_is_internal` (queried by the fcntl and
close paths) reports whether an fd is one of ours; `apsim_signal.c:pt_release`
closes and unregisters. `CLOEXEC` means the sockets vanish across a guest
`execve` (correct: a tracee that execs keeps being traced through the same
*process*, and the channel is re-established as needed).

### Bulk transfer helpers

Every multi-byte transfer goes through `apsim_signal.c:rdall`/`wrall`, which loop
over `read`/`write` until the full length is moved (retrying `EINTR`, treating a
0-byte read as EOF → failure). EOF is how each side learns the peer is gone.

### Wire protocol

Both ends are the *same apsim binary on one host*, so the wire carries native
host `int`s (little-endian, 4-byte) with **no ABI translation** — this is an
internal RPC between two copies of ourselves, not a guest-visible structure.

| direction | message | layout |
|---|---|---|
| tracee → tracer | **hello** (once, on connect) | 4 × int32 `{PT_MSG_HELLO, pid, nonce_lo, nonce_hi}` |
| tracer → tracee | **request** | 3 × int32 `{op, addr, data}` |
| tracee → tracer | **STOP** (unsolicited) | 4 × int32 `{PT_MSG_STOP, pid, signo, code}` |
| tracee → tracer | **reply** (per non-resuming request) | 2 × int32 `{err, val}` |

The **hello** precedes everything else on a fresh connection; it is the
authentication preamble the tracer checks in `pt_admit` (see below) before the
connection is allowed to register a tracee.

Refinements on the reply: `PT_GETREGS` appends 17 × uint32 (the register block,
§3) after its `{err,val}`; `PT_SETREGS`'s request is followed by 17 × uint32 from
the tracer, then a `{err,val}` reply; the bulk-IO channel ops `PT_CH_IOR` /
`PT_CH_IOW` (`0x100`/`0x101`, channel-only, never a guest request) stream `data`
bytes after the header in the relevant direction; and the **resume** ops
`PT_CONTINUE`/`PT_STEP`/`PT_KILL`/`PT_DETACH` get **no reply** — the tracee just
leaves its serve loop and resumes (or exits).

`PT_MSG_STOP` is the ASCII sentinel `0x53544f50` ("STOP"). Note the source
comment above the constants describes the STOP as three ints `{op,pid,signo}`;
the implementation (`trace_stop`, and the `int msg[4]` readers `pt_accept_new`
and `pt_pump_stops`) actually sends and consumes **four**, the fourth being the
`si_code`. The four-int form is authoritative.

---

## 3. The ptrace operations

The guest issues `ptrace(request, pid, addr, data)` as syscall 26 (the number is
`ptrace` in both the BSD a.out lineage and NetBSD, and the VAX `struct reg`
order is identical across them, so one case serves every personality). The
dispatcher is `apsim_syscall.c` case 26: `PT_TRACE_ME` is handled locally
(set `Traced`); every other request is relayed by `apsim_signal.c:pt_tracer_op`,
whose non-zero return becomes the guest `errno` and whose `*prv` becomes the
guest return value.

### Core operations

| request | value | args (guest) | what the tracer does over the channel |
|---|---|---|---|
| `PT_TRACE_ME` | 0 | — | **Local**, no channel: `Traced = 1`. The caller declares itself a tracee. |
| `PT_READ_I` | 1 | `addr` | Send `{op,addr,0}`; tracee `r32(addr)`; reply `{err,val}`; `val` → guest return (`NetBSD` returns the word). |
| `PT_READ_D` | 2 | `addr` | Same as `PT_READ_I` (no separate I/D space here). |
| `PT_WRITE_I` | 4 | `addr,data` | Send `{op,addr,data}`; tracee `w32(addr,data)`; reply `{err,0}`. |
| `PT_WRITE_D` | 5 | `addr,data` | Same as `PT_WRITE_I`. |
| `PT_CONTINUE` | 7 | `addr,sig` | Resume; if `addr != 0,1` set `R[PC]=addr`; if `sig` in 1..31 inject it (see below). No reply. |
| `PT_KILL` | 8 | — | Send `{8,..}`; tracee `_exit(128+9)`. No reply (channel closes; host `wait` reaps it). |
| `PT_DETACH` | 10 | `addr` | Resume and clear `Traced`; optional `R[PC]=addr`. No reply. |
| `PT_IO` | 11 | `&ptrace_io_desc` | Bulk memory copy either direction via `PT_CH_IOR`/`PT_CH_IOW` (see below). |
| `PT_STEP` | 32 | `addr,sig` | Arm one-instruction trace, then resume exactly like `PT_CONTINUE`. No reply. |
| `PT_GETREGS` | 33 | `&regbuf` | Send `{33,..}`; tracee replies `{err,val}` + 17 regs; tracer `w32`s them into `regbuf`. |
| `PT_SETREGS` | 34 | `&regbuf` | Tracer sends `{34,..}` + 17 regs read from `regbuf`; tracee applies them; reply `{err,0}`. |

### The register block

`struct reg` on the VAX is 17 longs; `apsim_signal.c:pt_getregs`/`pt_setregs`
marshal it directly from/to the live interpreter state:

```
  offset  index  field                         source in pt_getregs
   +0      g[0]   r0                            R[0]
   +4      g[1]   r1                            R[1]
    ...     ...    ...                           ...
   +44     g[11]  r11                           R[11]
   +48     g[12]  ap   (argument pointer)       R[12]
   +52     g[13]  fp   (frame pointer)          R[13]
   +56     g[14]  sp   (stack pointer)          R[14]
   +60     g[15]  pc   (program counter)        R[15]
   +64     g[16]  psl  (processor status long)  pack_ps()  = N<<3 | Z<<2 | V<<1 | C
```

`pack_ps`/`unpack_ps` (top of `apsim_signal.c`) reduce the PSL to just the four
condition-code bits, which is all the interpreter models. `tests/ptrace.s`
depends on this exact layout: it reads the child's `r6` at `regbuf+24`, sets
`r7` at `regbuf+28`, and computes `pc` deltas from `regbuf+60`.

On the tracer side, `pt_tracer_op` for `PT_GETREGS` writes the 17 words into the
*tracer's own* guest memory at `addr + 4*i`; for `PT_SETREGS` it reads them from
there and streams them to the tracee, which calls `pt_setregs`. Because the
tracee applies the block to its own `R[]`, a `PT_SETREGS` that rewrites `pc`/`sp`
takes effect the instant it resumes.

### Bulk memory: `PT_IO`

Word-at-a-time `PT_READ_D` is what the phase-1 probe uses, but a real debugger
moves memory in bulk. `PT_IO` takes a `struct ptrace_io_desc { op, offs, addr,
len }` (VAX layout, 4 longs at the guest pointer in `addr`). `pt_tracer_op`
decodes it, then:

- **read** (`PIOD_READ_D`/`PIOD_READ_I`): send `{PT_CH_IOR, offs, len}`, read the
  `{err}` reply, then `rdall` `len` bytes and `guest_write` them into the
  tracer's buffer `buf`.
- **write** (`PIOD_WRITE_D=2`/`PIOD_WRITE_I=4`): `guest_read` `len` bytes from the
  tracer's `buf`, send `{PT_CH_IOW, offs, len}` + those bytes, read the `{err}`
  reply.

The tracee half runs in its serve loop (`trace_stop`): `PT_CH_IOR` `malloc`s a
buffer, `guest_read`s its own memory at `addr`, and streams it back; `PT_CH_IOW`
`rdall`s the bytes and `guest_write`s them. Both cap `len` at 16 MiB
(`EINVAL` beyond). `pt_tracer_op` writes the transferred length back into
`piod_len` (offset +12). A single round trip moves the whole region.

### Signal injection on continue: `PtInjectSig`

`PT_CONTINUE(addr, sig)` with a non-zero `sig` in 1..31 means "resume, and this
time *deliver* that signal to the inferior rather than trapping on it again."
In the tracee's serve loop the `PT_CONTINUE`/`PT_STEP` case does:

```c
if (data >= 1 && data < 32) {
    Pending[data] = 1;
    PtInjectSig = (int)data;    /* deliver once, don't trace-stop */
    SigRaised = 1;
}
```

When the interpreter next runs `deliver_signals` (`apsim_lwp.c`), the guard is:

```c
if (Traced && s != 9) {
    if (PtInjectSig == s) { PtInjectSig = 0; deliver_one(s); }  /* real delivery */
    else                    trace_stop(s);                       /* re-trap */
}
```

So the injected signal is delivered through the normal `deliver_one` path
(handler, or default action) exactly once, instead of re-entering `trace_stop`.
`SIGKILL` (guest signal 9) is never trace-stopped — it always kills.

### Single-step: `TraceStep`

`PT_STEP` sets the per-LWP flag `TraceStep = 1` in the serve loop, then falls
through to the `PT_CONTINUE` resume. `TraceStep` is checked at the very bottom of
the instruction loop, after each instruction retires
(`apsim_core.c:exec`, near the `if (TraceStep)`):

```c
if (TraceStep) {
    TraceStep = 0;
    Pending[5] = 1;       /* SIGTRAP */
    SigRaised = 1;
    GSI[5].code = 2;      /* si_code TRAP_TRACE */
}
```

Exactly one guest instruction executes, then a synthetic `SIGTRAP` with
`TRAP_TRACE` becomes pending; on the next loop iteration `deliver_signals` sees
`Traced` and routes it to `trace_stop` — a fresh stop for the tracer to observe.
See [01](01-guest-machine.md) for the instruction loop this hook lives in. NetBSD
`gdb` prefers the sticky form: `PT_SETSTEP` sets `t->stepping`, and a subsequent
`PT_CONTINUE` is rewritten to `PT_STEP` on the wire by `pt_tracer_op` (`if (op ==
PT_CONTINUE && t->stepping) req[0] = PT_STEP;`).

### NetBSD debugger extensions (tracer-local)

Real `gdb` needs several NetBSD-specific requests that `pt_tracer_op` answers
*without touching the channel*, from the `struct tracee` state it already holds
(the tracee is single-LWP, so these are cheap synthetics):

| request | value | handled how |
|---|---|---|
| `PT_GET_SIGINFO` | 20 | Fill the guest `ptrace_siginfo` from `t->stopsig`/`t->stopcode`; `psi_lwpid = 1`. This is why the stop's `si_code` is carried — see the gdb thread-retag bug in §5. |
| `PT_SET_SIGINFO` | 19 | Accept, no-op (single-threaded stop). |
| `PT_GET_PROCESS_STATE` | 18 | Zeroed `{pe_report_event, pe_lwp}`: no pending event. |
| `PT_SET/GET_EVENT_MASK` | 16/17 | Accept / return none. |
| `PT_RESUME`/`PT_SUSPEND`/`PT_STOP` | 21/22/23 | No-op for the one LWP; `gdb` issues `PT_RESUME` before every `PT_CONTINUE`. |
| `PT_LWPNEXT` | 25 | Enumerate LWPs for `gdb`'s thread list: one LWP (`pl_lwpid` 1), input 0 = start. |
| `PT_LWPSTATUS` | 24 | Fill the named LWP (default the only one, lwpid 1). |
| `PT_SETSTEP` | 35 | `t->stepping = 1`. |
| `PT_CLEARSTEP` | 36 | `t->stepping = 0`. |

---

## 4. The stop protocol

### Reaching a trace-stop (tracee side)

Everything funnels through `apsim_signal.c:trace_stop(int gsig)`. It is entered
from `apsim_lwp.c:deliver_signals` whenever a deliverable, unblocked signal
arrives at a `Traced` process and it is not `SIGKILL` and not an injected signal.
The events that become a `SIGTRAP` stop are seeded in three places:

- **A planted `bpt`** — `apsim_core.c` opcode `0x03` calls `raise_fault(5)`.
  Under `Traced`, `apsim_core.c:raise_fault` treats *any* CPU fault as a trace
  event even with no guest handler installed: it sets `GSI[s].addr = R[PC]`,
  `GSI[s].code = 1` (`TRAP_BRKPT`), makes the signal pending, and returns 1 so
  the instruction aborts and the main loop routes it to `trace_stop`.
- **Single-step trap** — the `TraceStep` hook: `SIGTRAP`, `TRAP_TRACE` (2), after
  exactly one instruction.
- **Exec-stop** — `apsim_io.c` after a successful `execve` of a traced image sets
  `Pending[5]`, `GSI[5].code = 3` (`TRAP_EXEC`), stopping before the new image's
  first instruction. (The `si_code` is load-bearing for gdb; see §5.)

Any *other* signal (caught, ignored, or defaulted) also routes to `trace_stop`
under `Traced` — every non-`SIGKILL` signal is a ptrace stop opportunity, as on
the real kernel.

`trace_stop` then: (1) `pt_connect_tracer()` — connect the channel if not already
up, spinning until the tracer listens; failure clears `Traced` and returns
(resume untraced). (2) Send the STOP `{PT_MSG_STOP, getpid(), gsig,
GSI[gsig].code}`. (3) `kill(PtTracerPid, SIGCHLD)` — real ptrace `SIGCHLD`s the
tracer on every stop, and `gdb`'s async event loop waits on it. (4) **Park in the
serve loop** — an unbounded `for(;;)` that `rdall`s one request and services it
(the ops of §3), replying where required, and **returns** only on a resume op
(`PT_CONTINUE`/`PT_STEP`/`PT_DETACH`) or a broken channel (`rdall`/`wrall` failure
→ clear `Traced`, return, i.e. resume); `PT_KILL` `_exit`s from inside the loop.
While parked the tracee runs no guest code — "stopped" in every observable sense,
yet fully able to answer for its own registers and memory.

Note the STOP carries **guest** signal numbers and guest `si_code`s — the channel
speaks the guest's numbering end to end. Only the synthetic `wait` status below is
momentarily expressed in host terms, so it can flow through the shared
`wait_status_42` decoder.

### Seeing the stop as a synthetic `WIFSTOPPED` (tracer side)

The tracer's `wait` never returns from a host stop — the tracee never host-
stopped. Instead the `wait` family (`apsim_syscall.c` cases 7, 84, and NetBSD
`__wait450` case 449) call `apsim_signal.c:pt_wait` when `Gptrace` is set, and
`pt_wait` synthesizes the stop. Its contract: return 1 with `*rpid`/`*hst` set
(`rpid > 0` = an event, `rpid == 0` = `WNOHANG`-and-nothing), `-1` = `EINTR`,
`-2` = `ECHILD`. `*hst` is a **host-format** status; a trace-stop is encoded
`(host_sig << 8) | 0177` so the callers' `wait_status_42` maps it back to the
guest's stopped-status word uniformly (see [04](04-syscalls.md) for that decoder
and the wait cases).

`pt_wait` loops:

1. `pt_listener()` — ensure the listening socket exists (idempotent).
2. `pt_accept_new()` — `accept` every pending connect; read each new tracee's
   first STOP and `tracee_alloc` a slot with `stopped=1`.
3. `pt_pump_stops()` — `poll(0)` each live channel; a readable one either yields
   a queued STOP (mark `stopped`) or has hit EOF (the tracee exited — release the
   slot; the real exit is reaped below).
4. `waitpid(wpid, ..., opts | WNOHANG | WUNTRACED)` — reap genuine host exits and
   kills of any child (traced or not). If a reaped pid is a tracee that exited or
   was signalled, release its channel. Return the real status.
5. Scan `Tracee[]` for a queued trace-stop matching `wpid` (or any child when
   `wpid <= 0`): clear `stopped`, set `*hst = (sig_g2h(stopsig) << 8) | 0177`,
   return the tracee pid.
6. If `waitpid` said "no children" *and* `pt_ntracees() == 0`, genuine `ECHILD`
   (`-2`). Under `WNOHANG`, report nothing-ready (`rpid = 0`).
7. If `pt_deliverable_pending()` — a caught, unblocked, non-`SIGCHLD` signal is
   pending — return `EINTR` (`-1`) so the guest `wait` is interruptible.
8. Otherwise **block**: `poll` the listener plus every live channel with a 200 ms
   cap, **dropping the GIL** around the `poll` (`gil_block_enter`/`_leave`) so a
   sibling LWP — e.g. gdb's own event thread — runs while this one waits. Loop.

The 200 ms cap re-probes periodically so a stop that raced the poll setup, or a
signal that should interrupt, is never missed. `pt_deliverable_pending`
deliberately excludes `SIGCHLD` (guest 20): the tracer's own `SIGCHLD` from step
3 of `trace_stop` is the wakeup, not an interruption.

### Stop/continue message flow

A single-step round, tracee on the left, tracer on the right:

```
tracee                                  tracer
  | running guest code                    | wait() -> pt_wait()
  |                                        |   pt_listener() binds @apsim.pt.<tracerpid>
  | step trap / bpt / exec-stop            |   poll(channels + listener), GIL dropped
  | deliver_signals: Traced -> trace_stop  |
  |   pt_connect_tracer:                   |
  |     connect @apsim.pt.<ppid>  ───────► | accept()  (pt_accept_new)
  |   send {STOP, pid, 5, code}  ────────► | read STOP -> t->stopped=1, stopsig=5
  |   kill(tracer, SIGCHLD)      ────────► | (wakes the poll)
  |   park: rdall(request)...              | pt_wait: *hst=(SIGTRAP<<8)|0177 -> WIFSTOPPED
  | ◄──────  {PT_GETREGS, 0, 0}            | pt_tracer_op(GETREGS)  (+ GET_SIGINFO, ...)
  |  {err,val} + 17 regs   ──────────────► | w32 into gdb's regbuf
  | ◄──────  {PT_STEP, addr, sig}          | (resume op: no reply)
  |   TraceStep=1; maybe R[PC]=addr; return|   t->stopped=0
  | run one instruction                    |
  | TraceStep hook -> SIGTRAP pending      |
  | deliver_signals -> trace_stop  (again) | (loops back to wait())
```

`PT_CONTINUE` is identical except `TraceStep` is not armed, so the tracee runs
until its *next* trace event (another trap, a signal, or exit).

---

## 5. The gdb use case, and a lifecycle caveat

### The self-tracing probe

`tests/ptrace.s` is one binary that forks and debugs itself end to end — the
minimal exercise of every core op:

```
  child: PT_TRACE_ME, set r6=0xcafe, plant marker, bpt
  parent (tracer):
    wait        -> WIFSTOPPED, SIGTRAP(5)
    PT_GETREGS  -> child r6 == 0xcafe          (cross-process register read)
    PT_READ_D   -> marker == 0x1234abcd        (cross-process memory read)
    PT_WRITE_D  -> plant 0xf00d in child's flag
    PT_IO r/w   -> bulk-read marker, bulk-write flag2
    PT_SETREGS  -> set child r7 = 0x1234
    PT_STEP x2  -> two single steps; pc advances by exactly one byte (nop)
    PT_CONTINUE -> child verifies r7, flag, flag2; exits 0
    wait        -> WIFEXITED, status 0
```

Because the tracee serves its *own* memory and registers, none of this touches
another address space, and labels resolve to the same guest VA in both processes
(guest fork copies the image), so the tracer names the child's `marker` and
`flag` directly.

### Driving real gdb

With the host-thread + GIL LWP model ([06](06-lwp-gil-threads.md)), the actual
multithreaded C++ NetBSD `gdb 11` runs under apsim and drives this channel.
`tests/netbsd/rescue.sh` (opt-in `NBGDB=<root>`) runs the batch:

```
    APSIM_PTRACE=1 gdb -batch -ex starti -ex stepi -ex stepi -ex continue \
        --args /bin/echo GDBRAN
```

asserting the target stopped, three-plus `0x…` PC lines disassembled, `GDBRAN`
printed, and the inferior `exited normally`. What composes there:

- `gdb`'s `run`/`starti` `fork`s the inferior, which `PT_TRACE_ME`s and execs;
  the **exec-stop** (`SIGTRAP`, `TRAP_EXEC`) lands `starti` at the rtld entry.
- `stepi` sends `PT_SETSTEP`+`PT_CONTINUE`, which `pt_tracer_op` rewrites to
  `PT_STEP`; the `TraceStep` hook advances the PC by exactly one instruction and
  re-stops. `x/4i $pc` disassembles real VAX instructions read back over the
  channel with `PT_IO`/`PT_READ`.
- `continue` resumes with no step; the inferior runs to a clean
  `[Inferior 1 exited normally]`, reaped through `pt_wait`'s `waitpid` arm.

One implementation note worth keeping in mind: gdb's `nbsd-nat.c` does `if (code
<= SI_USER) return` *before* it re-tags the stopped thread's ptid from `(pid)` to
`(pid, lwp)`. Reporting the `SIGTRAP` `si_code` as 0 (`SI_USER`) made gdb skip the
re-tag and assert `switch_to_thread: thr != NULL`. This is why every stop carries
a real code — `TRAP_EXEC`(3), `TRAP_BRKPT`(1), `TRAP_TRACE`(2) — in `GSI[5].code`,
propagated to `t->stopcode` and served by `PT_GET_SIGINFO`. (Separately,
`starti`/`stepi` also needed the `F_SETFL` `O_NONBLOCK` personality translation —
`0x4` NetBSD vs `0x800` Linux — so gdb's non-blocking event-pipe drain does not
hang; unrelated to the channel proper.)

### fork of a traced tree

A guest `fork` under `Gptrace` (`apsim_syscall.c` cases 2/66/282) resets the
child's ptrace state — closes every reserved channel fd, clears `PtFdN`,
`PtListen`, `PtToTracer`, `Traced`, `TraceStep`, and calls
`pt_init_tracer_state()` — because a freshly forked child is nobody's tracee and
nobody's tracer yet (there is no automatic `TRACEFORK`) and must not inherit a
stale table or channel.

### Lifecycle caveat: a tracee waiting for a tracer that never listens

`pt_connect_tracer` retries `connect` (20 ms sleeps) until the tracer's listener
appears — correct while the tracer is merely slow to reach its first `wait`. The
retry is **bounded** so a tracer that dies before ever listening (or never acts
as a tracer) cannot hang the tracee forever: it gives up after `PT_CONNECT_TRIES`
(≈10 s), and short-circuits as soon as it notices the tracer is gone — when
`getppid()` no longer returns the pid captured at `PT_TRACE_ME`, i.e. the tracee
was reparented on the tracer's death. On give-up it returns -1 and `trace_stop`
resumes the tracee untraced.

Once the channel *is* established, the failure mode is likewise benign — any
`rdall`/`wrall` error in `trace_stop` clears `Traced` and resumes the tracee
untraced, so a tracer that dies mid-session releases its tracees.

The fix is defensive-only (a retry bound plus tracer-death detection); it has no
dedicated probe, because the multi-process orphan-lifecycle race it guards
against could not be made deterministic in the `.s` harness. `tests/ptrace.s`
exercises the normal connect path.

---

## Source map

All ptrace logic is in `apsim_signal.c` unless noted.

| symbol | role |
|---|---|
| `Gptrace` / `Traced` (globals) | feature gate / this-process-is-a-tracee role |
| `trace_stop` | tracee: emit STOP, park, serve requests until resume |
| `pt_connect_tracer` | tracee: connect to `@apsim.pt.<ppid>` (retries until listener up) |
| `pt_getregs` / `pt_setregs` | marshal `R[]`+`pack_ps()` ↔ the 17-word `struct reg` |
| `pt_listener` / `pt_addr` | tracer: the abstract listening socket and its name |
| `pt_accept_new` / `pt_pump_stops` | tracer: harvest new connects and queued STOPs |
| `tracee_by_pid` / `tracee_alloc` / `pt_ntracees` | tracer: the `Tracee[PT_TRACEES]` table |
| `pt_wait` | tracer: virtualized `wait` yielding a synthetic `WIFSTOPPED` |
| `pt_tracer_op` | tracer: relay one ptrace request over a tracee's channel |
| `pt_reserve` / `pt_release` / `pt_is_internal` | internal fd reservation (≥300, `CLOEXEC`) |
| `rdall` / `wrall` | full-length channel transfer |
| `TraceStep` hook — `apsim_core.c:exec` | single-step trap after exactly one instruction |
| `raise_fault` — `apsim_core.c` | CPU fault → trace event under `Traced` |
| exec-stop — `apsim_io.c` (post-`execve`) | `SIGTRAP`/`TRAP_EXEC` before the first insn |
| `deliver_signals` — `apsim_lwp.c` | route a signal to `trace_stop` or inject it |
| guest entry — `apsim_syscall.c` | `ptrace(2)` case 26; `wait` cases 7 / 84 / 449 |
