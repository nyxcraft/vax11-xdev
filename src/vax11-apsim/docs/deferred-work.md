# Deferred work, caveats and known limitations

A living inventory of what is **not** done in apsim: work deliberately deferred,
behaviour that is approximate, boundaries that are permanent by design, and
ideas parked as out-of-scope-but-interesting.

Current as of commit `d008534` (2026-07-25). There are no `TODO`/`FIXME` markers
in the sources — the code documents decisions at the point they are made, and
this file is the single place open work is tracked. Keep it that way: when an
item is closed, delete it here and say so in the commit message.

**Status key** — `OPEN` not started · `PARTIAL` some of it landed · `BY DESIGN`
a deliberate boundary, not a bug · `WON'T FIX` considered and declined.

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

## 1. Permanent boundaries (BY DESIGN — do not re-litigate)

These are not bugs and are not on the roadmap. They are recorded so a reviewer
does not file them again.

| Boundary | Why |
|---|---|
| **Not a sandbox.** Guest syscalls become real host syscalls with the invoking user's privileges; `APSIM_ROOT` is path convenience, not confinement. | Stated in [README.md](../README.md) and [11-threat-model.md](design/11-threat-model.md). Run untrusted guests inside a real OS sandbox. |
| **User mode only** — no MMU, no privileged processor state, no device model, no guest kernel. | apsim stands in for the kernel at the `chmk` boundary. Privileged opcodes (`ldpctx`, `svpctx`, `mtpr`, `mfpr`, `prober`, `probew`, `chme`/`chms`/`chmu`, `xfc`) correctly fault rather than execute, which [tests/privop.s](../tests/privop.s) pins — that fault is the branch a guest reaches when it executes stray data. `rei` is the exception: its user-visible half (restore PC and PSW from the stack) is implemented. |
| **Little-endian LP64 Linux/glibc host**, GCC or Clang, with `-fwrapv` and `-fno-strict-aliasing` required. | Enforced at compile time by `_Static_assert`s in [apsim.h](../apsim.h); documented in the README's *Platform contract*. |
| **Guest process table _is_ the host process table** — `fork`/`execve`/`wait` are real host operations. | Deliberate: it is what makes job control, ptrace and `ps` work against real host state. |
---

## 2. Instruction set (ISA)

**Closed.**  Everything this section tracked is done, and what is left is one
architectural boundary that is now precisely characterised and tested rather
than merely asserted.

Done: the condition codes, the RET frame, operand signatures and the mandatory
faults (`3951d36`, `6331028`); the floating faults and EMOD's multiplier
extension; the interlocked queues, including the entries reached by following a
corrupt link; the variable-bit-field access type, so a short literal is refused
as a field base; the PSW trap enables `IV`/`FU`/`DV`/`T`, reached from a
procedure entry mask as well as from BISPSW, with the integer and decimal
overflow TRAPS, the floating underflow FAULT and the architecture's own
single-step; the arithmetic `si_code`s; fault restartability, for reserved-mode,
reserved-operand, floating AND memory-management faults; `VVCVT`; and `XFC`
consuming no operand specifier.

**Opcode coverage is 385 / 388 (99%)** — the three remaining are `escd`, `esce`
and `escf`, the two-byte-opcode PREFIX bytes, which are not instructions and
cannot be executed.  Every opcode apsim implements is exercised.  Note this is
**presence** coverage, not semantic coverage of every addressing mode, initial
condition code and outcome — see §5.4.  The probes do pin condition codes,
operand order and exact results, because that is where the longword forms
turned out to be wrong.

### 2.1 Vector arithmetic exceptions are not DELIVERED — `BY DESIGN`

The vector unit's arithmetic does not route through the scalar fault path, and
that part is correct: VAX vector exceptions are recorded in vector state (the
vector arithmetic exception register) and delivered asynchronously, not as a
fault on the scalar instruction that issued the operation.  Faulting that
instruction would be a signal the hardware does not send.

What this entry previously understated is what apsim does *instead*, which is
not nothing.  An element whose operation is invalid — a divide by zero — is
left holding sign=1, exponent=0: the VAX **reserved-operand encoding**.  That is
the one bit pattern every scalar floating instruction refuses, so the moment
ordinary code reads the element it takes a reserved-operand fault.  The element
is not left holding a plausible number that propagates quietly; the failure is
loud, at the point of use rather than the point of origin.  `tests/vecfp.s`
check 16 pins the poisoning, `tests/fpexc.s` pins the fault it causes.

What is genuinely absent is the exception REGISTER and its asynchronous
delivery, so a program cannot ask "did any element fault, and which one".
Modelling that means inventing the register format, since the real one is in a
manual figure — worth doing only alongside a guest that reads it, and no Unix
userland touches the vector unit at all.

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

`opcov.sh` records "opcode executed at least once", and on that measure the ISA
is **saturated**: 385 of 388, the three remainders being `escd`/`esce`/`escf`,
which are two-byte-opcode PREFIX bytes rather than instructions. Presence
coverage has nothing left to say. What it still does not measure is initial
condition-code combinations, operand boundaries and overlap, branch directions,
or syscall personality x error class.

Three of the dimensions it was blind to are now covered directly, because each
is where defects were actually found:

- **Condition codes** — `tests/cctest.s` and `tests/intwb.s` assert N/Z/V/C
  against the architecture for the instructions whose codes were wrong.
- **Addressing modes** — `tests/addrmode.s` covers index scaling per data type,
  autoincrement/autodecrement amounts and ordering, deferred autoincrement
  advancing by the pointer size, index applied after a deferred base, and the
  displacement forms. Its check 6 asserts the ABSENCE of a memory reference: the
  base register points at unmapped memory and only base+index*size is real, so
  a spurious base read is a SIGSEGV. Verified to fail when the index-mode bug is
  reinstated.
- **Exceptional paths** — the probes added while closing §2 assert the *kind* of
  exception and the state left behind, not merely that something happened:
  `pswtrap.s` (trap vs fault, and the result stored or not stored),
  `resmode.s` and `memfault.s` (restartability — the destination sentinel and
  the autoincrement register after a fault), `privop.s` (a fault reached with
  data after the opcode, not a well-formed operand).

What remains is the combinatorial part — every opcode against every addressing
mode against every initial condition-code state — which wants generated tests or
a differential oracle (§5.5) rather than hand-written probes. Note that the
saturated presence number makes this *more* important, not less: it is now the
only coverage axis with anything left on it, so "99%" must not be read as the
ISA being 99% verified.

**Effort** large · **Risk** low · **Impact** medium — the specific dimensions
where bugs were found are pinned; the rest is breadth.

### 5.5 Coupled oracle — `PARTIAL`, structural

Probes are assembled with **this project's own assembler**, which shares its ISA
table with apsim, so a shared error (wrong opcode, operand width, access class)
is invisible to an assemble-then-run test. Mitigations in place: hand-encoded
`.byte` probes ([resmode.s](../tests/resmode.s), the G/H patterns in
`fltlit.s`, the reserved and privileged opcodes in [privop.s](../tests/privop.s)),
and expected values derived from the architecture manual, from an algebraic
identity, or from an independently built reference — never from apsim's output.
The vector probes go one step further where the encoding is an apsim convention
rather than architecture: [vecfp.s](../tests/vecfp.s) checks each vector-scalar
operation against the vector-vector form over a broadcast vector, which is the
architectural *definition* of a vector-scalar operation and so is a derivation
rather than a restatement of the implementation. The real fix is a **differential oracle** — trace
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
- **The vector exception register and its asynchronous delivery.** The vector
  unit itself is implemented and now fully exercised ([vec.s](../tests/vec.s),
  [vecbic.s](../tests/vecbic.s), [vecfp.s](../tests/vecfp.s)); what is missing
  is the state through which the hardware *reports* an arithmetic exception, so
  a program cannot ask which elements faulted (§2.1). Modelling it means
  inventing a register format, since the real one is in a manual figure. Kept
  here because VAX vector hardware was rare and the Unix userlands apsim targets
  predate it — not because the corpus happens to skip it. If a vector-using
  binary turns up, this moves to §2.

---

## 8. Recently closed (for context)

So the same ground is not re-covered. See the commit for each.

| Area | Closed by |
|---|---|
| ISA section closed: memory-fault restartability, `VVCVT`, `XFC` operand | `d008534` |
| Vector F/G/D arithmetic, quadword load/store/gather/scatter — coverage 385/388 | `faa830d` |
| PSW trap enables `IV`/`FU`/`DV`/`T`; fault restartability; field-base access class; corrupt queue links; arithmetic `si_code`s | `7b045d9` |
| errno translation complete (131/131); every sysctl node a shipped binary asks for | `52a9b81` |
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
