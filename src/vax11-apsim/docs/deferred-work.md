# Deferred work, caveats and known limitations

A living inventory of what is **not** done in apsim: work deliberately deferred,
behaviour that is approximate, boundaries that are permanent by design, and
ideas parked as out-of-scope-but-interesting.

Current as of commit `6331028` (2026-07-25). There are no `TODO`/`FIXME` markers
in the sources — the code documents decisions at the point they are made, and
this file is the single place open work is tracked. Keep it that way: when an
item is closed, delete it here and say so in the commit message.

**Status key** — `OPEN` not started · `PARTIAL` some of it landed · `BY DESIGN`
a deliberate boundary, not a bug · `WON'T FIX` considered and declined.

**Working rule.** Every behavioural fix lands with a regression probe that fails
against the pre-fix binary (see [tests/README.md](../tests/README.md)). An item
below is not "done" until that exists.

**How impact is judged.** The goal is that everything *practical* works, so the
yardstick is the architecture and the ABI — not whether the current test corpus
happens to exercise something. "No binary we run today needs it" is a reason to
schedule an item later, never a reason to call it unimportant or to close it.
Silently-wrong results outrank missing diagnostics.

---

## 1. Permanent boundaries (BY DESIGN — do not re-litigate)

These are not bugs and are not on the roadmap. They are recorded so a reviewer
does not file them again.

| Boundary | Why |
|---|---|
| **Not a sandbox.** Guest syscalls become real host syscalls with the invoking user's privileges; `APSIM_ROOT` is path convenience, not confinement. | Stated in [README.md](../README.md) and [11-threat-model.md](design/11-threat-model.md). Run untrusted guests inside a real OS sandbox. |
| **User mode only** — no MMU, no privileged processor state, no device model, no guest kernel. | apsim stands in for the kernel at the `chmk` boundary. Privileged opcodes (`rei`, `ldpctx`, `svpctx`, `mtpr`, `mfpr`, `prober`, `probew`, `chme`/`chms`/`chmu`) correctly fault rather than execute. |
| **Little-endian LP64 Linux/glibc host**, GCC or Clang, with `-fwrapv` and `-fno-strict-aliasing` required. | Enforced at compile time by `_Static_assert`s in [apsim.h](../apsim.h); documented in the README's *Platform contract*. |
| **Guest process table _is_ the host process table** — `fork`/`execve`/`wait` are real host operations. | Deliberate: it is what makes job control, ptrace and `ps` work against real host state. |

---
## 2. Instruction set (ISA)

Most of this section is closed.  Done: the condition codes, the RET frame,
operand signatures and the mandatory faults (`3951d36`, `6331028`); the
floating faults and EMOD's multiplier extension; the interlocked queues,
including the entries reached by following a corrupt link; the variable-bit-
field access type, so a short literal is refused as a field base; the PSW trap
enables `IV`/`FU`/`DV`/`T`, reached from a procedure entry mask as well as from
BISPSW, with the integer and decimal overflow TRAPS, the floating underflow
FAULT and the architecture's own single-step; the arithmetic `si_code`s, so a
handler can tell overflow from divide-by-zero from subscript range; and fault
restartability -- a faulting instruction now rolls back the autoincrement and
autodecrement its own specifiers applied, which is the property that makes a
VAX fault a fault.  What remains:

### 2.1 Vector arithmetic exceptions — `BY DESIGN`

The vector unit's divide and arithmetic deliberately do not route through the
scalar fault path.  VAX vector exceptions are recorded in vector state (the
vector arithmetic exception register) and are delivered asynchronously rather
than faulting the scalar instruction that issued them, and that state is not
modelled.  Raising a scalar SIGFPE from a vector divide would be a signal the
hardware does not send, which is worse than not sending one.

Closing it means modelling the vector exception state and its asynchronous
delivery, which is only worth doing alongside a guest that uses it -- and no
Unix userland does.

### 2.2 Opcode coverage: the vector unit — `PARTIAL` (349/388, 89%)

`tests/opcov.sh` reports which opcodes the suite executes.  The scalar ISA is
now complete: `tests/fpghx.s` added the two-operand G/H arithmetic, ACB, EMOD
and POLY in both formats, the D/F <-> H converts and the octaword address
forms; `tests/privop.s` added the privileged and reserved instructions, covered
by confirming they FAULT (which is the branch a guest reaches when it executes
stray data, and it must get SIGILL rather than have the emulator abort out from
under it) plus `rei`, which apsim implements and so is covered by running;
`tests/intwb.s` picked up the last three word-logical forms.  313 -> 349.

What is left is 36 vector opcodes: the F/G/D vector arithmetic and compares
(`vvaddf`/`vsaddf` and the sub/mul/div/cmp families), the quadword
load/store/gather/scatter (`vldq`, `vstq`, `vgathq`, `vscatq`), `vsync` and
`vvcvt`.  `tests/vec.s` covers the longword forms, so the machinery -- the
control word, VLR/VMR/VCR, the mask -- is already exercised; the gap is the
floating data types through the same paths.  Reachable with the idioms vec.s
already uses; simply not yet written.

Note the denominator flatters the number in one direction and understates it in
another.  `escd`/`esce`/`escf` (3 of the 388) are the two-byte-opcode PREFIX
bytes, not instructions -- nothing can ever "execute" them, so 385 is the real
ceiling.  Against that, and counting only what a user-mode program can reach,
the scalar side is 100%.

And this remains **presence** coverage (each opcode executed at least once),
not semantic coverage of every addressing mode, initial condition code and
outcome — see §5.4.  The probes added here do pin condition codes, operand
order and exact results, because the longword forms of the same instructions
turned out to be wrong in exactly those places.

### 2.3 Restartability after a MEMORY fault — `OPEN`, narrow

A fault raised while evaluating operand specifiers now rolls back the register
side effects those specifiers applied, so the instruction can be restarted --
that is what makes a VAX fault a fault, and `tests/resmode.s` case 9 pins it.
The rollback covers the reserved addressing mode and the reserved-operand and
floating faults.

It does NOT cover a memory-management fault taken during the operand walk.
apsim checks `MemFault` only after the instruction body has run, so a wild
address in an early specifier lets the instruction execute with a garbage
operand before SIGSEGV is reported.  The signal, and the PC reported with it,
are right; what is wrong is that the instruction is not restartable, and any
store it made stands.

**Effort** small · **Risk** low · **Impact** low — it matters only to a guest
that handles SIGSEGV and resumes at the faulting instruction, which needs demand
paging or a guard-page grower.  Real ones (a stack grower, a GC read barrier)
exist, but none of the shipped userland does it.

### 2.4 XFC consumes an operand specifier — `WON'T FIX`

The shared `as/instrs` declares one operand for `xfc`, so apsim decodes a
specifier byte before reaching the fault; on real hardware the bytes after XFC
are implementation-defined and the processor consumes none of them.  Not
observable: XFC always faults and never resumes, so how far the PC would have
advanced cannot be seen.  Noted because it surprised the probe that covers it
(`tests/privop.s`), which had to hand it a well-formed specifier.

## 3. Syscalls and ABI

Most of this section is closed: the syscall-number collisions, the socket layer
(families, creation flags, addresses, `paccept`), `sysctl` (every node a shipped
binary asks for, plus `CTL_QUERY` name resolution), `open`/`openat` flag
translation, `EFAULT` for bad pointers, and errno translation (all 131 host
errnos accounted for). What remains:

### 3.1 Other ABI shortfalls — `PARTIAL`

- **`*at` resolution** — the dirfd is honoured, but resolution is not modelled
  as strictly parent-relative in every case; it composes correctly and has not
  been audited case by case.
- **`sigaltstack` state** is tracked (`Gonstack`, `AltSp`) but the full
  save/restore semantics across nested handlers are unverified.

Checked and found sound, so no longer listed: `stat`'s 64-bit time fields
(verified against known mtimes either side of the 2038 boundary — `ls -l` shows
1999, 2026 and 2040 correctly), and bad syscall-argument pointers, which now
return `EFAULT`.

### 3.2 Personality dispatch shape — `OPEN`, architectural

Dispatch is one shared `switch` plus a `Knetbsd`-gated remap into a private
`0x1000+` slot range. A per-personality number→operation table (the LUT idea)
would express the collisions declaratively. It fixes *number* collisions only,
not ABI *layout* differences (which is where the real work is), and the
collisions are now concentrated in ~15 handled low numbers — so this is a
readability/structure investment, not a correctness one.

---

## 4. Signals, threads and process model

### 4.1 Process-wide state that should be per-LWP — `PARTIAL`

apsim runs one host thread per guest LWP behind a GIL, and a blocking syscall
DROPS that GIL, so a sibling executes guest code while this LWP is still inside
its syscall. Anything mutable the emulator keeps across that boundary has to be
per-thread. Two cases:

- **`sync_sigign` mirrors the guest's SIG_IGN/blocked state for the tty stop
  signals to the host with `sigaction`, which is process-wide by definition.**
  With multiple LWPs, one blocking `SIGTTOU` flips the host disposition for
  every thread. A per-LWP model needs `pthread_sigmask` on the owning thread
  plus a reference-counted process-wide disposition. `OPEN`.
- The memory-fault state (`InSyscall`, `MemFault`, `SyscallFault`) was
  process-wide and is now `_Thread_local`, matching the condition codes and
  `SigDepth` beside it. Closed.

**Impact** low in practice (the tty-signal path is effectively single-threaded)
· **Risk** medium to change.

### 4.2 Multithreaded guest `fork` — `BY DESIGN` (documented dependency)

Guest `fork` calls host `fork()` while sibling LWP threads may exist, and the
child keeps interpreting — calling `malloc`, stdio and pthread routines that are
not async-signal-safe — before any `exec`. The child reinitialises the pthread
objects it inherited. This is safe under glibc's implementation but is **not**
portable POSIX. Alternatives (all declined for now): comprehensive
`pthread_atfork` handling, rejecting multithreaded fork, or
serialise-and-reconstruct into a fresh host process. Recorded in the README's
*Platform contract*.

---

## 5. Testing and infrastructure

### 5.1 Fuzzing beyond the loader — `PARTIAL`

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

### 5.2 No CI — `OPEN` (blocked)

There is no CI workflow because this is a **local repository with no remote**.
`make check` and `make check-san` exist as the local equivalents. If a remote is
ever added, the tiers the review proposed are the right shape: per-change
(GCC + Clang builds, deterministic probes, ASan+UBSan, short fuzz smoke),
nightly (NetBSD integration, TSan, longer fuzzing), scheduled (multi-hour
fuzzing, corpus minimisation).

### 5.3 TSan for the LWP tests — `OPEN`

Not yet run; the reviewer's container rejected the process memory layout. The
LWP/GIL and signal paths are exactly where it would pay.

### 5.4 Coverage is presence, not semantics — `PARTIAL`

`opcov.sh` records "opcode executed at least once". It still does not measure
initial condition-code combinations, operand boundaries and overlap, branch
directions, or syscall personality x error class.

Two of the dimensions it was blind to are now covered directly, because both are
where defects were actually found:

- **Condition codes** — `tests/cctest.s` and `tests/intwb.s` assert N/Z/V/C
  against the architecture for the instructions whose codes were wrong.
- **Addressing modes** — `tests/addrmode.s` covers index scaling per data type,
  autoincrement/autodecrement amounts and ordering, deferred autoincrement
  advancing by the pointer size, index applied after a deferred base, and the
  displacement forms. Its check 6 asserts the ABSENCE of a memory reference: the
  base register points at unmapped memory and only base+index*size is real, so
  a spurious base read is a SIGSEGV. Verified to fail when the index-mode bug is
  reinstated.

What remains is the combinatorial part — every opcode against every addressing
mode against every initial condition-code state — which wants generated tests or
a differential oracle (§5.5) rather than hand-written probes.

**Effort** large · **Risk** low · **Impact** medium — the specific dimensions
where bugs were found are now pinned; the rest is breadth.

### 5.5 Coupled oracle — `PARTIAL`, structural

Probes are assembled with **this project's own assembler**, which shares its ISA
table with apsim, so a shared error (wrong opcode, operand width, access class)
is invisible to an assemble-then-run test. Mitigations in place: hand-encoded
`.byte` probes ([resmode.s](../tests/resmode.s), the G/H patterns in
`fltlit.s`), and expected values derived from the architecture manual rather
than from apsim's output. The real fix is a **differential oracle** — trace
against an independent VAX implementation (SIMH) and diff register/CC/memory
state per instruction. That is the single highest-value testing item left.

### 5.6 The NetBSD tier is not hermetic — `OPEN`

`tests/netbsd/rescue.sh` depends on host `hostname`, `/etc/shells`, `/proc`,
live PTYs, a fixed TCP port (18099) and mutable files inside `NBROOT`, so
parallel or repeated runs can interfere. It should run in an isolated temp root
with cleanup traps and a dynamically allocated port. Download integrity is
already handled (pinned SHA-512 in `fetch-sets.sh`).

---

## 6. Environment caveats (not apsim bugs)

- **WSL2 steps `CLOCK_REALTIME`.** Measured here jumping **±54 s** in both
  directions while `CLOCK_MONOTONIC` advanced cleanly. Any test that times
  itself with `date` can fail spuriously — this produced a phantom `sleep 1`
  failure that looked exactly like an emulator regression. `rescue.sh` now uses
  `/proc/uptime`. **Never assert on wall-clock deltas**; if a timing test is
  needed, use a monotonic source.
- **`vax11-as` emits one pre-existing warning** (`printcounters` conflicting
  types in `asmain.c`) — vintage K&R source, untouched, not from apsim.

---

## 7. Out of scope, but interesting

Not planned; recorded because they keep coming up.

- **A host abstraction layer** (`host_linux.c` + a small interface) isolating
  `/proc`, `prctl`, `getdents64`, abstract `AF_UNIX` sockets, `SO_PEERCRED`,
  `getrandom`, `pipe2`, `SIGSTKFLT` and monotonic condvars — the prerequisite
  for any non-Linux port. Only worth doing if a second host target is real.
- **Converting all `-fwrapv`-dependent arithmetic to explicit unsigned modular
  form.** The flag is required and pinned by the `arithovf` tripwire; the two
  cases that were UB *even with* the flag (signed left shifts in `EDIV`/`ASHQ`)
  are already fixed. The rest is churn without behaviour change.
- **A full-machine simulator** (MMU, privileged state, devices, a real guest
  kernel). A different project — SIMH already does it.
- **JIT / threaded dispatch** for interpreter speed. The `-O2` switch dispatch
  is fast enough that nothing in the suites is interpreter-bound.
- **Vector unit completion.** Implemented but almost entirely unexercised
  (§2.5). Kept here only because VAX vector hardware was rare and the Unix
  userlands apsim targets predate it — not because the corpus happens to skip
  it. If a vector-using binary turns up, this moves to §2.

---

## 8. Recently closed (for context)

So the same ground is not re-covered. See the commit for each.

| Area | Closed by |
|---|---|
| socket/socketpair creation-flag translation; unmappable families refused | `2974de9` |
| EFAULT for bad syscall-argument pointers | `0746d52` |
| Guest memory faults (wild pointer -> SIGSEGV); index-mode spurious base load | `638343d` |
| AF_UNIX socket addresses returned; in/out addrlen honoured | `4e77b96` |
| sysctl CTL_QUERY enumeration -- sysctlbyname / sysctl(8) work | `49df5b5` |
| sysctl divisor nodes (CLOCKRATE/LOADAVG/UVMEXP2/CP_TIME/...); silent fallback made visible | `db67808` |
| Interlocked queue alignment/alias/interlock checks; misc.s queue test made layout-independent | `fa2bb0c` |
| FP reserved-operand/overflow/div-zero faults; EMOD multiplier extension; KERN_FSCALE + HW sysctls | `3500579` |
| open(2)/openat(2) flag translation unified; System V open flag values; open-time file locks | `707cc02` |
| Reserved addressing modes/operands, INDEX trap, MOVTUC state, CVT overflow V | `6331028` |
| NetBSD `__getlogin`/`__setlogin`, compat-stub collisions, `__syscall`, `getrandom`, 64-bit `truncate`/`ftruncate` | `3f3a1d5` |
| Loader split into a pure parser + libFuzzer target | `a066129` |
| Harness exit-status checks, `set -e` failure handling, sanitizer targets, pinned set checksums | `798d611` |
| Platform-contract static asserts, cmsg alignment, `strdup` OOM, signal-pipe race, `EDIV`/`ASHQ` shift UB | `edf89ca` |
| NZVC conformance, RET frame PSW, divide-by-zero SIGFPE, `cvtbf`/`divd3` signatures | `3951d36` |
| NetBSD socket low cluster (27–32) + msghdr/MSG translation | `2e36ed0` |
