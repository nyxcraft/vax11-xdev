# Work still open

Everything apsim has left to do. Nothing else — an item is deleted from here
when it is finished, and the commit that finished it says so.

If you are looking for something that used to be in this file: permanent
boundaries, environment caveats and out-of-scope ideas moved to
[design/12-boundaries.md](design/12-boundaries.md), and the table of closed
work to the end of [history.md](history.md). Neither is work, and mixing them
in here made the list look longer than it was.

There are no `TODO`/`FIXME` markers in the sources — the code documents
decisions at the point they are made, and this file is the single place open
work is tracked.

**Status key** — `OPEN` not started · `PARTIAL` some of it landed.

**Working rule.** Every behavioural fix lands with a regression probe that fails
against the pre-fix binary (see [tests/README.md](../tests/README.md)). An item
below is not "done" until that exists.

Two habits worth keeping, both of which caught real problems: build the pre-fix
binary from HEAD and run the *new* probe against it, rather than trusting that
it would have failed; and when a probe passes on the first try, prove its checks
are live by inverting each conditional branch in turn and confirming the probe
exits with exactly that check's id. A probe whose failure path is broken passes
for the wrong reason — `run.sh`'s `undefsym` check exists because one did.

**How impact is judged.** The goal is that everything *practical* works, so the
yardstick is the architecture and the ABI — not whether the current test corpus
happens to exercise something. "No binary we run today needs it" is a reason to
schedule an item later, never a reason to call it unimportant or to close it.
Silently-wrong results outrank missing diagnostics.

---

## 1. Signals, threads and process model

### 1.1 Process-wide state that should be per-LWP — `PARTIAL`

apsim runs one host thread per guest LWP behind a GIL, and a blocking syscall
DROPS that GIL, so a sibling executes guest code while this LWP is still inside
its syscall. Anything mutable the emulator keeps across that boundary has to be
per-thread. One case is left:

**`sync_sigign` mirrors the guest's SIG_IGN/blocked state for the tty stop
signals to the host with `sigaction`, which is process-wide by definition.**
With multiple LWPs, one blocking `SIGTTOU` flips the host disposition for every
thread. A per-LWP model needs `pthread_sigmask` on the owning thread plus a
reference-counted process-wide disposition.

**Impact** low in practice (the tty-signal path is effectively single-threaded)
· **Risk** medium to change.

## 2. Testing and infrastructure

### 2.1 Fuzzing beyond the loader — `PARTIAL`

The image-parser fuzzer is done (`make fuzz` / `fuzz-smoke`, see
[tests/fuzz/README.md](../tests/fuzz/README.md)): `apsim_loadparse.c` is a
dependency-free unit, so the fuzzer drives exactly the code the real loader
runs. The remaining targets from the testing review, in value order:

1. **Instruction decoder + one-step executor** — random bytes, registers and
   condition codes over bounded guest memory; execute exactly one instruction or
   until a fault. Seed with every opcode and addressing-mode encoding.
2. **Floating-point helpers** — fuzz F/D/G/H unpack/arith/convert/repack with
   known-answer vectors plus properties (pack∘unpack stable, convert
   consistency).
3. **Syscall marshalling** — guest pointers, lengths, flags, iovecs, msghdrs
   against a **fake host backend**; must not perform real host syscalls.
4. **Stateful short instruction sequences** — only inside an outer OS sandbox
   with a temp filesystem, no network, and resource limits.

The pattern is established: extract a dependency-free unit, give it a
contract, assert the contract in the target.

### 2.2 No CI — `OPEN` (blocked)

There is no CI workflow because this is a **local repository with no remote**.
`make check` and `make check-san` exist as the local equivalents. If a remote is
ever added, the tiers the review proposed are the right shape: per-change
(GCC + Clang builds, deterministic probes, ASan+UBSan, short fuzz smoke),
nightly (NetBSD integration, TSan, longer fuzzing), scheduled (multi-hour
fuzzing, corpus minimisation).

### 2.3 TSan for the LWP tests — `OPEN`

Not yet run; the reviewer's container rejected the process memory layout. The
LWP/GIL and signal paths are exactly where it would pay.

### 2.4 Coverage is presence, not semantics — `PARTIAL`

`opcov.sh` measures one thing: was each opcode executed at least once. On that
axis the ISA is **saturated** — 385 of 388, the three remainders being
`escd`/`esce`/`escf`, which are two-byte-opcode PREFIX bytes and cannot be
executed at all. So presence has nothing left to say, and this is now the only
coverage axis with anything on it: **"99%" must not be read as the ISA being
99% verified.**

Unmeasured: every opcode against every addressing mode against every initial
condition-code state, operand boundaries and overlap, branch directions, and
syscall personality × error class. The dimensions where defects were actually
found — condition codes, addressing modes, and the kind of exception a fault
leaves behind — are pinned by hand-written probes, but that is depth at
specific points, not breadth. Closing the rest wants generated tests or a
differential oracle (§2.5); hand-written probes will not get there.

**Effort** large · **Risk** low · **Impact** medium.

### 2.5 Coupled oracle — `PARTIAL`, structural

Probes are assembled with **this project's own assembler**, which shares its ISA
table with apsim, so a shared error (wrong opcode, operand width, access class)
is invisible to an assemble-then-run test. Partly mitigated — hand-encoded
`.byte` probes, and expected values derived from the architecture manual, an
algebraic identity, or an independently built reference rather than from
apsim's output — but those are per-probe discipline, not a structural answer,
and they cannot cover an error in a table both sides read.

The fix is a **differential oracle**: trace against an independent VAX
implementation (SIMH) and diff register/CC/memory state per instruction. That
is the single highest-value testing item left, and it is the only one that also
closes the breadth problem in §2.4.

### 2.6 The NetBSD tier is not hermetic — `OPEN`

`tests/netbsd/rescue.sh` depends on host `hostname`, `/etc/shells`, `/proc`,
live PTYs, a fixed TCP port (18099) and mutable files inside `NBROOT`, so
parallel or repeated runs can interfere. It should run in an isolated temp root
with cleanup traps and a dynamically allocated port. Download integrity is
already handled (pinned SHA-512 in `fetch-sets.sh`).

---
