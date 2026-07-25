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

The condition-code, RET-frame, operand-signature and mandatory-fault work is
done (commits `3951d36`, `6331028`). What remains:

### 2.1 Floating-point exceptional semantics — `PARTIAL`

Done: reserved operands, floating overflow and floating divide-by-zero now raise
the faults the architecture requires (SIGILL for a reserved operand, SIGFPE for
the arithmetic faults) with the destination left untouched, and EMOD honours its
multiplier-extension operand, splitting an unrounded product. What remains:

- **Underflow has no trap-enable modelling.** Flushing to zero is the correct
  behaviour with FU clear, which is the default, so this is right for ordinary
  code — but a program that sets FU (via `bispsw $0x40`) to request underflow
  traps will not get them, because apsim does not model the PSW trap-enable bits
  (`IV`, `FU`, `DV`, `T`) at all. Integer overflow's `IV` enable has the same
  gap. Modelling those four bits is the prerequisite for both.
- **Vector arithmetic exceptions are not raised.** The vector unit's divide and
  arithmetic deliberately do not route through the scalar fault path, because
  VAX vector exceptions are recorded in vector state rather than faulting the
  scalar instruction; that state is not modelled.

**Effort** medium · **Risk** low · **Impact** medium — the remaining cases are
opt-in behaviour (a program must enable the traps), not silent wrong answers.

### 2.2 Interlocked queue reserved-operand cases — `PARTIAL`

Done: `INSQHI`/`INSQTI`/`REMQHI`/`REMQTI` now enforce quadword alignment of the
header (and of an inserted entry), reject an entry that aliases the header, and
honour the secondary interlock — bit 0 of the header's forward link — by doing
nothing and reporting C=1 when the queue is marked busy.

What remains is narrow: a queue whose links are *corrupt* (an entry that is
itself misaligned, reached by following a link rather than supplied as an
operand) is still traversed rather than faulted. The architecture validates the
entry it reaches; apsim validates only the operands it was given.

**Effort** small · **Risk** low · **Impact** low — it needs an already-corrupt
queue to observe.

### 2.3 Field-base access class — `OPEN`, minor

A variable-bit-field base (`.vb`) is encoded in the shared ISA table as
`ACCR+TYPB`, not a distinct field access class, so the decoder cannot tell a
field base from an ordinary byte read. Consequence: a **short literal used as a
field base** — reserved on real hardware — is not faulted. Fixing it means
adding a field access class to [instrs](../../common/instrs) (or a fixup in
[vaxisa.h](../../common/vaxisa.h)) and teaching `decode_opnd` about it.

### 2.4 Reserved-mode fault sequencing — `PARTIAL`, documented caveat

A reserved addressing mode is detected during the operand walk and raised
*after* it, so autoincrement/autodecrement side effects from earlier operands
have already been applied; a real VAX would not have applied them. This only
matters to a program that catches SIGILL and resumes — vanishingly unlikely for
an instruction no assembler emits. Documented at the flag in
[apsim_core.c](../apsim_core.c). A true fix is a pre-validation pass over all
specifiers before any side effect.

### 2.5 Opcode coverage — `PARTIAL` (313/388, 80%)

`tests/opcov.sh` reports which opcodes the suite executes. The scalar gap is
largely closed: `tests/intwb.s` now covers the word/byte integer ALU
(add/sub/mul/div/bis/bic/xor/inc/dec/mneg), `popr`/`pushr`, `bbsc`/`bbcs`,
`movpsl`, `callg`, the two-operand D_floating forms, `movo`/`clro`, and the
integer to G/H_floating converts — 35 opcodes, taking coverage from 71% to 80%.
All of it verified correct against the architecture; no defect was found there.

What is left uncovered:

- **Privileged / not applicable in user mode** — `rei`, `ldpctx`, `svpctx`,
  `mtpr`, `mfpr`, `prober`, `probew`, `chme`/`chms`/`chmu`. These are covered by
  *faulting* correctly, not by executing.
- **The vector unit** — `vvaddf/d/g`, `vsadd*`, `vvsub*`, `vvmul*`, `vvdiv*`,
  `vvcmp*`, `vldq`, `vstq`, `vgathq`, `vscatq`, `vsync`, `vvcvt`.
- **A tail of G/H arithmetic** — `subg2`, `divg2`, `acbg`, `emodg`, `polyg` and
  the H equivalents, `cvtdh`/`cvtfh`/`cvthf`/`cvthd`, `movah`/`movao`/`pushah`/
  `pushao`, `clrh`.

Note this remains **presence** coverage (opcode executed at least once), not
semantic coverage of addressing modes, initial condition codes and outcomes —
see §5.4. The intwb probe does pin condition codes deliberately, because that is
where the longword forms of the same instructions turned out to be wrong.

---

## 3. Syscalls and ABI

Number collisions are closed for the ranges that matter (commits `2e36ed0`,
`3f3a1d5`): the socket low cluster (27–32), `__getlogin`(49), and the latent
`compat_*` stubs now report ENOSYS instead of running an unrelated BSD/SysV
handler. What remains:

### 3.1 Socket address families and accept coverage — `PARTIAL`

Creation-flag translation and address return are done. What is left:

- **Only `AF_UNIX` and `AF_INET` are supported.** `sockaddr_g2h` can express no
  other family, so `AF_INET6` is refused with `EAFNOSUPPORT` at socket creation
  — deliberate and well-defined (a guest's `getaddrinfo` falls back to IPv4),
  but it does mean no IPv6. Supporting it means teaching both sockaddr
  converters `sockaddr_in6` *and* translating the family number (NetBSD's
  `AF_INET6` is 24, Linux's is 10).
- **`paccept`(456) is unimplemented** (clean ENOSYS). It is NetBSD's
  accept-with-flags-and-sigmask; the flags half already has a translator, but
  the `sigmask` argument needs care in apsim's synchronous signal model.

**Effort** medium (each) · **Risk** low · **Impact** low-medium — IPv6 is the
larger of the two, and it fails cleanly rather than wrongly.

### 3.2 `sysctl` coverage — `PARTIAL`

Two rounds of work closed the parts that were broken or silently wrong:

- Every node carrying data is implemented (`KERN_FSCALE`, `KERN_CCPU`,
  `KERN_CLOCKRATE`, `KERN_NGROUPS`, `KERN_DOMAINNAME`, `KERN_CP_TIME`,
  `VM_LOADAVG`, `VM_UVMEXP2`, `VM_MAXSLP`, `VM_USPACE`, the `HW_*` group), after
  a sweep of the shipped userland for missed MIBs.
- `CTL_QUERY` node enumeration is implemented, so `sysctlbyname()` — which
  resolves a name by walking the tree — works, and with it `sysctl -a`,
  `sysctl <name>` and the 60-odd shipped binaries that link the call.
- The unknown-node fallback still returns success with an empty result, which is
  correct for nodes apsim has no data for (`HW_IOSTATS` — no disks;
  `KERN_TKSTAT`; `VM_METER`), but it now logs the miss under `-s`/`-d` so the
  next gap is findable rather than silent.

What remains is the shape of the table rather than a defect: it advertises only
the nodes apsim answers, so a name outside that set fails to resolve instead of
returning wrong data. Adding a node means adding both a handler and a table
entry; they are deliberately kept in step so a name can never resolve to
something unimplemented.

**Effort** small per node · **Risk** low · **Impact** low now that the API works.

### 3.3 `errno_h2g` residual tail — `PARTIAL` (measured: no practical gap)

Measured against the bundled NetBSD `errno.h`: of every errno that exists on
both systems, **none** is left unmapped-and-divergent — the table covers all 41
that differ, including the whole network group. The residual is 31 *Linux-only*
errnos with no NetBSD counterpart (`ECHRNG`, `ELIBACC`, `ERESTART`, the STREAMS
and keyring families) whose numbers collide with unrelated NetBSD values if they
ever escaped. They are not reachable from the syscalls apsim forwards, so this
is a belt-and-braces item: mapping the unmappable onto `EIO` would close it.

**Effort** trivial · **Risk** low · **Impact** low (unreachable in practice).

### 3.4 Other ABI shortfalls — `PARTIAL`

- **`*at` resolution** — the dirfd is honoured, but resolution is not modelled
  as strictly parent-relative in every case; it composes correctly and has not
  been audited case by case.
- **`sigaltstack` state** is tracked (`Gonstack`, `AltSp`) but the full
  save/restore semantics across nested handlers are unverified.

Checked and found sound, so no longer listed: `stat`'s 64-bit time fields
(verified against known mtimes either side of the 2038 boundary — `ls -l` shows
1999, 2026 and 2040 correctly), and bad syscall-argument pointers, which now
return `EFAULT`.

### 3.5 Personality dispatch shape — `OPEN`, architectural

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
