# Deferred work, caveats and known limitations

A living inventory of what is **not** done in apsim: work deliberately deferred,
behaviour that is approximate, boundaries that are permanent by design, and
ideas parked as out-of-scope-but-interesting.

Current as of commit `0df9406` (2026-07-25). There are no `TODO`/`FIXME` markers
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
| **The MFVP/MTVP `regnum` values are an apsim convention** (0=VLR, 1=VMR<31:0>, 2=VMR<63:32>, 3=VCR), not the architecture's. | Every other vector encoding now follows the VAX MACRO and Instruction Set Reference ch.10 — the control word, the VCMP conditions, the VVCVT functions, the VAER layout and the disabled-fault reporting. These four numbers are the one thing the manual gives only as a figure. Both ends of the encoding are ours, so the sole cost is running a genuine VMS vector binary, which is out of scope above. |
---

## 2. Syscalls and ABI

**Closed.**  The syscall-number collisions, the socket layer (families, creation
flags, addresses, `paccept`), `sysctl` (every node a shipped binary asks for,
plus `CTL_QUERY` name resolution), `open`/`openat` flag translation, `EFAULT`
for bad pointers, errno translation (131 of 131 host errnos), the `*at` family,
and `sigaltstack` are all done and pinned.

Two entries were carried here for a while as "implemented but not audited", and
auditing them is what closed the section — with opposite results, which is the
argument for auditing rather than assuming either way:

- **The `*at` family was correct.**  `tests/atfam.s` walks all twelve members
  against a dirfd that is not the cwd: relative paths resolve against the
  dirfd, absolute paths ignore it, and every `AT_*` flag does what it says.
  That last part is the one that had to be checked rather than reasoned about,
  because the flag BITS differ — guest `AT_SYMLINK_NOFOLLOW` (0x200) is the
  host's `AT_REMOVEDIR`/`AT_EACCESS`, and guest `AT_REMOVEDIR` (0x800) is a
  host automount bit — so passing them raw would not ignore a flag, it would
  perform a different operation.  The translation was already right; the probe
  is verified to fail if it is removed.

- **`sigaltstack` was wrong**, in everything a program can ask rather than in
  what it does.  Running a handler on the alternate stack was right, including
  the rule that a nested handler does not switch again.  But the query form
  reported the derived TOP as `ss_sp` and a fabricated `0x4000` as `ss_size`,
  so the ordinary save-and-restore idiom did not restore — it drifted further
  every round.  `ss_flags` never reported `SS_ONSTACK`, which is the one
  question the query form exists to answer.  The stack could be replaced while
  a handler stood on it, and a too-small size or a junk flag word was accepted
  in silence.  All fixed and pinned by `tests/altstack.s`.

The collision set is now fully pinned as well: `tests/nbsock.s` covers all six
of the socket numbers NetBSD reassigned (27-32) and `tests/nbsysc.s` the
`compat_*` stubs.  `accept` (30) was the last one unguarded, and it is the
easiest of the six to break quietly — BSD 30 is `utime`, which takes different
arguments and can plausibly return 0, so a broken remap looks like a successful
accept that yields fd 0.  The probe pushes a byte through the accepted
descriptor, which is what tells the two apart.

### 2.1 Personality dispatch shape — `WON'T FIX`

Dispatch is one shared `switch` plus a `Knetbsd`-gated remap into a private
`0x1000+` slot range.  The recurring suggestion is a per-personality
number→operation table.  Declining it, now that the collision set is measured
rather than estimated: it is **fourteen numbers**, all in one block, each
carrying a comment naming both meanings and the hazard.  A table per
personality would be several hundred entries of which those fourteen matter,
which is harder to audit, not easier — and it addresses only *number*
collisions, while the actual difficulty is ABI *layout* differences, which no
dispatch shape fixes.

Reclassified from `OPEN` because leaving it open implied the work was wanted
and merely unscheduled.  It is not wanted.  If a third personality with heavy
overlap ever arrives, revisit — the fourteen cases and their probes are exactly
the specification a table would have to satisfy.

---

## 3. Signals, threads and process model

### 3.1 Process-wide state that should be per-LWP — `PARTIAL`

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

### 3.2 Multithreaded guest `fork` — `BY DESIGN` (documented dependency)

Guest `fork` calls host `fork()` while sibling LWP threads may exist, and the
child keeps interpreting — calling `malloc`, stdio and pthread routines that are
not async-signal-safe — before any `exec`. The child reinitialises the pthread
objects it inherited. This is safe under glibc's implementation but is **not**
portable POSIX. Alternatives (all declined for now): comprehensive
`pthread_atfork` handling, rejecting multithreaded fork, or
serialise-and-reconstruct into a fresh host process. Recorded in the README's
*Platform contract*.

---

## 4. Testing and infrastructure

### 4.1 Fuzzing beyond the loader — `PARTIAL`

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

### 4.2 No CI — `OPEN` (blocked)

There is no CI workflow because this is a **local repository with no remote**.
`make check` and `make check-san` exist as the local equivalents. If a remote is
ever added, the tiers the review proposed are the right shape: per-change
(GCC + Clang builds, deterministic probes, ASan+UBSan, short fuzz smoke),
nightly (NetBSD integration, TSan, longer fuzzing), scheduled (multi-hour
fuzzing, corpus minimisation).

### 4.3 TSan for the LWP tests — `OPEN`

Not yet run; the reviewer's container rejected the process memory layout. The
LWP/GIL and signal paths are exactly where it would pay.

### 4.4 Coverage is presence, not semantics — `PARTIAL`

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
- **Exceptional paths** — the ISA probes assert the *kind* of
  exception and the state left behind, not merely that something happened:
  `pswtrap.s` (trap vs fault, and the result stored or not stored),
  `resmode.s` and `memfault.s` (restartability — the destination sentinel and
  the autoincrement register after a fault), `privop.s` (a fault reached with
  data after the opcode, not a well-formed operand).

What remains is the combinatorial part — every opcode against every addressing
mode against every initial condition-code state — which wants generated tests or
a differential oracle (§4.5) rather than hand-written probes. Note that the
saturated presence number makes this *more* important, not less: it is now the
only coverage axis with anything left on it, so "99%" must not be read as the
ISA being 99% verified.

**Effort** large · **Risk** low · **Impact** medium — the specific dimensions
where bugs were found are pinned; the rest is breadth.

### 4.5 Coupled oracle — `PARTIAL`, structural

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

### 4.6 The NetBSD tier is not hermetic — `OPEN`

`tests/netbsd/rescue.sh` depends on host `hostname`, `/etc/shells`, `/proc`,
live PTYs, a fixed TCP port (18099) and mutable files inside `NBROOT`, so
parallel or repeated runs can interfere. It should run in an isolated temp root
with cleanup traps and a dynamically allocated port. Download integrity is
already handled (pinned SHA-512 in `fetch-sets.sh`).

---

## 5. Environment caveats (not apsim bugs)

- **WSL2 steps `CLOCK_REALTIME`.** Measured here jumping **±54 s** in both
  directions while `CLOCK_MONOTONIC` advanced cleanly. Any test that times
  itself with `date` can fail spuriously — this produced a phantom `sleep 1`
  failure that looked exactly like an emulator regression. `rescue.sh` now uses
  `/proc/uptime`. **Never assert on wall-clock deltas**; if a timing test is
  needed, use a monotonic source.
- **`vax11-as` emits one pre-existing warning** (`printcounters` conflicting
  types in `asmain.c`) — vintage K&R source, untouched, not from apsim.

---

## 6. Out of scope, but interesting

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
- **The rest of the vector processor's system state** — VPSR and VSAR as
  readable registers, `VMAC`/`VTBIA`, and saving/restoring vector state across a
  context switch. The instruction set and its arithmetic exceptions are
  implemented and exercised ([vec.s](../tests/vec.s),
  [vecbic.s](../tests/vecbic.s), [vecfp.s](../tests/vecfp.s),
  [vecexc.s](../tests/vecexc.s)), including the disabled fault by which those
  exceptions reach software. What is left is reached only through MFPR/MTPR,
  which is privileged and correctly faults — so it is the machinery a KERNEL
  would need, out of scope for a user-mode simulator (§1) rather than deferred.

---

## 7. Recently closed (for context)

So the same ground is not re-covered. See the commit for each.

| Area | Closed by |
|---|---|
| **Syscalls and ABI — section closed and removed**: `*at` audited (12 members, no defect), `sigaltstack` query/restore + SS_ONSTACK + validation fixed, `accept`(30) remap pinned | this commit |
| Vector arithmetic exceptions: VAER, the disabled fault, ETYPE results; VCMP and VVCVT encodings corrected against the manual | `0df9406` + this commit |
| **Instruction set — section closed and removed**; coverage 385/388 (the three are prefix bytes, not instructions) | `d008534` |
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
