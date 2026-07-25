# apsim — permanent boundaries and non-goals

What apsim deliberately does **not** do, and why. Nothing here is on the
roadmap; it is recorded so a reviewer does not file it again, and so the
[deferred-work tracker](../deferred-work.md) can be read as what it claims to
be — a list of work that is actually left.

Three kinds of thing live here: boundaries that are **by design**, caveats that
belong to the **environment** rather than to apsim, and ideas that are **out of
scope but keep coming up**.

---

## By design

These are not bugs and are not on the roadmap. They are recorded so a reviewer
does not file them again.

| Boundary | Why |
|---|---|
| **Not a sandbox.** Guest syscalls become real host syscalls with the invoking user's privileges; `APSIM_ROOT` is path convenience, not confinement. | Stated in [README.md](../../README.md) and [11-threat-model.md](11-threat-model.md). Run untrusted guests inside a real OS sandbox. |
| **User mode only** — no MMU, no privileged processor state, no device model, no guest kernel. | apsim stands in for the kernel at the `chmk` boundary. Privileged opcodes (`ldpctx`, `svpctx`, `mtpr`, `mfpr`, `prober`, `probew`, `chme`/`chms`/`chmu`, `xfc`) correctly fault rather than execute, which [tests/privop.s](../../tests/privop.s) pins — that fault is the branch a guest reaches when it executes stray data. `rei` is the exception: its user-visible half (restore PC and PSW from the stack) is implemented. |
| **Little-endian LP64 Linux/glibc host**, GCC or Clang, with `-fwrapv` and `-fno-strict-aliasing` required. | Enforced at compile time by `_Static_assert`s in [apsim.h](../../apsim.h); documented in the README's *Platform contract*. |
| **Guest process table _is_ the host process table** — `fork`/`execve`/`wait` are real host operations. | Deliberate: it is what makes job control, ptrace and `ps` work against real host state. |
| **The MFVP/MTVP `regnum` values are an apsim convention** (0=VLR, 1=VMR<31:0>, 2=VMR<63:32>, 3=VCR), not the architecture's. | Every other vector encoding now follows the VAX MACRO and Instruction Set Reference ch.10 — the control word, the VCMP conditions, the VVCVT functions, the VAER layout and the disabled-fault reporting. These four numbers are the one thing the manual gives only as a figure. Both ends of the encoding are ours, so the sole cost is running a genuine VMS vector binary, which is out of scope above. |
### Multithreaded guest `fork`

Guest `fork` calls host `fork()` while sibling LWP threads may exist, and the
child keeps interpreting — calling `malloc`, stdio and pthread routines that are
not async-signal-safe — before any `exec`. The child reinitialises the pthread
objects it inherited. This is safe under glibc's implementation but is **not**
portable POSIX. Alternatives (all declined for now): comprehensive
`pthread_atfork` handling, rejecting multithreaded fork, or
serialise-and-reconstruct into a fresh host process. Recorded in the README's
*Platform contract*.

---

---

## Environment caveats (not apsim bugs)

- **WSL2 steps `CLOCK_REALTIME`.** Measured here jumping **±54 s** in both
  directions while `CLOCK_MONOTONIC` advanced cleanly. Any test that times
  itself with `date` can fail spuriously — this produced a phantom `sleep 1`
  failure that looked exactly like an emulator regression. `rescue.sh` now uses
  `/proc/uptime`. **Never assert on wall-clock deltas**; if a timing test is
  needed, use a monotonic source.
- **`vax11-as` emits one pre-existing warning** (`printcounters` conflicting
  types in `asmain.c`) — vintage K&R source, untouched, not from apsim.
---

## Out of scope, but interesting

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
  implemented and exercised ([vec.s](../../tests/vec.s),
  [vecbic.s](../../tests/vecbic.s), [vecfp.s](../../tests/vecfp.s),
  [vecexc.s](../../tests/vecexc.s)), including the disabled fault by which those
  exceptions reach software. What is left is reached only through MFPR/MTPR,
  which is privileged and correctly faults — so it is the machinery a KERNEL
  would need, out of scope for a user-mode simulator (§1) rather than deferred.