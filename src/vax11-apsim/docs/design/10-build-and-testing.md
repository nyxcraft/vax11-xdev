# 10 — Build system and test framework

This part covers how apsim is built (and the meaning of each compiler flag) and
how it is tested (the probe suite, the coverage tooling, and the build-flag
tripwires).

## 1. Build layout

apsim is built by `src/vax11-apsim/Makefile`, which includes the shared
`src/common/config.mk`. That shared file also serves the vintage `vax11-as` and
`vax11-das` tools, but **apsim deliberately does not use the shared `COMPAT`
flag set** — it has its own, because apsim is modern C while as/das are
K&R-vintage sources.

The units and their single shared header:

```
OBJS = apsim.o apsim_core.o apsim_signal.o apsim_lwp.o apsim_io.o \
       apsim_syscall.o apsim_call.o apsim_load.o apsim_loadparse.o
HDRS = apsim.h apsim_loadparse.h ../common/universe.h ../common/vaxisa.h \
       ../common/vaxfp.h  ../common/instrs  ../common/instrs.esc
SYSINC = $(wildcard apsim_sys_*.inc)      # do_syscall's switch fragments
```

`apsim_core.c` is the only unit that includes the ISA tables (`vaxisa.h`,
`vaxfp.h`), so `Optab` and the softfloat helpers are a single instance; the
other units get the shared interface through `apsim.h` alone. Each object
depends on all of `HDRS`, so a change to any table or to the shared header
rebuilds everything. `apsim_syscall.o` additionally depends on `SYSINC` — the
14 `apsim_sys_*.inc` fragments whose `case` bodies it `#include`s (see
[04 §2.2](04-syscalls.md)) — so editing a fragment rebuilds the switch. The
universe set is generated: `../common/universe.h` comes from `universes.tsv` via
`make -C ../common`, so a change there is picked up by ld, as, apsim, and libc
alike.

## 2. Compiler flags, split by intent

apsim's `CFLAGS` are organized into two named groups so the distinction is
explicit in the Makefile.

### 2.1 `APSIM_SEMANTIC` — required for correct behaviour

```
APSIM_SEMANTIC = -std=gnu17 -fwrapv -fno-strict-aliasing -pthread
```

These change the generated program; they are correctness guarantees, not
tuning.

- **`-std=gnu17`** — the dialect apsim is written in: mixed declarations,
  `_Thread_local`, `_Noreturn`, `__VA_ARGS__`, `long long`, and (with the
  `_GNU_SOURCE` that `apsim.h` defines before any system header) the
  POSIX.1-2008 / BSD library surface apsim calls (`openat` and the `*at`
  family, `readlink`, `strdup`, `pread`, `clock_nanosleep`, the `AT_*`/`O_*`/
  `CLD_*` constants, …). The **GNU** dialect (not strict `c17`) is chosen on
  purpose: strict ISO sets `__STRICT_ANSI__`, which makes glibc *hide* that
  library surface, so apsim would fail to compile without sprinkling
  feature-test macros everywhere. gnu17 keeps it visible.
- **`-fwrapv`** — the interpreter relies on two's-complement wraparound for
  signed overflow (VAX add/sub/mul and the V condition code). Without it, that
  arithmetic is undefined behaviour a compiler may exploit.
- **`-fno-strict-aliasing`** — guest memory and some host structures are read
  and written through pointers of different types; strict aliasing would make
  that UB. (Note: the guest-memory accessors are actually byte-based and do not
  pun — see [01](01-guest-machine.md) — so this flag is mostly insurance.)
- **`-pthread`** — one host thread per guest LWP plus the GIL ([06](06-lwp-gil-threads.md));
  sets the reentrant threading environment (and links libpthread on older
  libc; modern glibc ≥2.34 folds pthread into libc, so linking no longer
  strictly needs it).

An important, honestly-documented nuance: on the current GCC/glibc the binary
runs the full test suite correctly *even without* `-fwrapv`,
`-fno-strict-aliasing`, or `-pthread` — because the code was written to avoid
the underlying UB (int64 intermediates in the ALU, byte-based memory accessors,
and threading that libc supports). So these flags are guarantees against UB the
code *depends on by contract*, not observably-load-bearing today. Two
regression **tripwires** (§4.3) pin the observable behaviour they protect, so a
future regression built without the flag fails loudly instead of miscompiling.

### 2.2 `APSIM_WARN` — diagnostics only

```
APSIM_WARN = -Wall -Wextra -Wformat=2 -Wstrict-prototypes -Wmissing-prototypes \
             -Wshadow -Wcast-qual -Wpointer-arith \
             -Werror=implicit-function-declaration
```

These do not change the generated program; they catch bugs at compile time.
apsim builds **warning-clean** under all of them — there are no `-Wno-*`
suppressions. The history of getting here:

- `-fcommon` was dropped: apsim's globals were single-sourced (one real
  definition, `extern` in `apsim.h`), so it links `-fno-common` (the default).
- `-Wmissing-prototypes` drove making 64 single-owner functions `static` (from
  4 static functions to 67); every remaining non-static function has a real
  cross-module prototype in `apsim.h`, so the actual module interface is
  visible.
- Only **`implicit-function-declaration`** is fatal (`-Werror=`): an undeclared
  pointer-returning function silently truncated to `int` is a real LP64 hazard.
  The rest stay non-fatal so a newly-enabled warning can serve as a cleanup
  queue rather than breaking the build.
- The stricter conversion warnings (`-Wconversion` ~360, `-Wsign-conversion`
  ~250) are deliberately *not* enabled: in an emulator that truncates 64→32 to
  guest words on nearly every line, the overwhelming majority are
  intentional-by-design. They remain a future queue.

The vintage as/das keep `config.mk`'s `COMPAT` (which has the `-Wno-*`
suppressions their K&R style needs); the strict profile is apsim-specific.

## 3. Runtime options

apsim reads a set of `APSIM_*` environment variables at startup
([07](07-process-loading.md) has the full list); the ones relevant to
development are:

- `VAX11_UNIVERSE` — the guest era/universe: any name or alias in
  `../common/universes.tsv` (`auto`, `bsd42`/`bsd43`/`bsd44`, `net2`, `netbsd`
  and its `netbsdaout`/`netbsd15elf` variants, `openbsd`/`openbsd64`, `ultrix`,
  `svr2`, `sys3`, `32v`, `v8`…). Auto-detects from the image when `auto`.
- `-s` / `APSIM_*` tracing — `-s` traces each syscall entry/exit; `-t` traces
  each instruction; `APSIM_TRACEDIR` redirects the trace to a per-pid file.
- `APSIM_WATCH=<addr>` — report every guest write into `[addr, addr+4)`.
- `APSIM_OPCOV=<file>` — opcode-execution coverage (§4.2).
- `APSIM_NET`, `APSIM_PTRACE`, `APSIM_LWPDBG` — opt-ins for sockets, the ptrace
  channel, and LWP-lifecycle tracing.

## 4. The test framework

There is no macro facility in the assembler, so tests are written as
freestanding VAX assembly probes that self-check and print `ok`. The framework
is three harnesses plus a coverage tool, all under `tests/`. `tests/README.md`
documents the probe convention in full; the essentials:

### 4.1 The probe convention

A probe assembles with `vax11-as`, runs under `vax11-apsim`, and must print
exactly `ok`. Each check is numbered: the current test id lives in `r11`, and
on a failed check the probe exits with that id, so a red run tells you *which*
assertion failed (`echo $?`), not merely that one did. Branches to the (far)
`fail` label use the assembler's `jXXX` jump forms (byte-displacement `bXXX`
would be "Branch too far"). The mandatory design rule: **expected values are
independently derived from VAX semantics** — hand-computed results, algebraic
identities, round-trips — never "compare to whatever apsim currently prints",
which would pass even when the emulator is wrong.

### 4.2 The harnesses

- **`run.sh`** — the a.out probe suite. Job control (against a real pty via
  `jc.c`), SVR2 shared memory and IPC, ptrace, LWP create/park/wake/kill, the
  full instruction-group probes (`intalu`, `intcvt`, `fpfd`, `fpgh`, `cistr`,
  `cidec`, `cibit`, `ctrl`, `vec`, `vecbic`, `misc`), the syscall round-trips
  (`syscov`), the regression probes (`regress`, `ashovf`, `divovf`), and the
  build-flag tripwires (`arithovf`, `memrw`). Each instruction/syscall probe
  carries dozens of independently-checked assertions (≈600 total).
- **`netbsd/rescue.sh`** — end-to-end: runs real NetBSD/4.xBSD rescue binaries
  under apsim, including **dynamically-linked** ones (`dynamic echo` and a
  `dynamic sh` pipeline through `ld.elf_so` + `libc.so`), and (opt-in
  `NBGDB=<root>`) a real gdb session driving an inferior through
  `starti`/`stepi`/`continue` to exit — the strongest integration test,
  exercising static and dynamic loading, syscalls, signals, LWPs, and the ptrace
  channel together. Real **OpenBSD/VAX 5.4** static binaries (`/bin`, `/sbin`)
  are validated the same way when a base set is supplied — `ls`/`ls -l`, `pwd`,
  `df`, `ps`, `sysctl`, `mount` all run under `VAX11_UNIVERSE=openbsd`.
- **`opcov.sh`** — the opcode-coverage report. It runs `run.sh` with
  `APSIM_OPCOV` set (so every apsim invocation records the opcodes it executes
  in `OpcovHit[]`, dumped at exit by `opcov_dump`), then reports coverage
  against the 388-opcode ISA (from `common/instrs{,.esc}`) and **names the
  uncovered opcodes** — the worklist for expanding coverage. The suite exercises
  ~70% of the ISA; most of the remainder is privileged/system ops that cannot
  run in user mode (`halt`, `rei`, `ldpctx`, `mtpr`, the `chm*` family, `bpt`)
  and the float/quadword vector variants.

The coverage instrument is a single predictable branch per instruction in
`exec()`, active only when `APSIM_OPCOV` names a file, so it has no effect on
normal runs.

### 4.3 The build-flag tripwires

Two probes pin the observable behaviour the `APSIM_SEMANTIC` flags guarantee,
so a regression built without the flag fails in the suite:

- **`arithovf.s`** (`-fwrapv`) — signed `add`/`sub`/`mul` at the overflow
  boundary must produce the two's-complement wrapped result and set V; a
  no-overflow control checks V stays clear.
- **`memrw.s`** (`-fno-strict-aliasing`) — a value written at one width reads
  back correctly at another, including at unaligned addresses (the contract a
  type-punning rewrite of the memory accessors would have to preserve).

Both pass with or without the flags on the current compiler (the code avoids
the UB), so their value is as tripwires for a *future* regression that
reintroduces the dependency.

### 4.4 Regression tests tie to fixes

Every bug fix in this codebase carries a regression probe:

- `divovf.s` — `divl2`/`ediv` of INT_MIN/-1 set V instead of trapping (no host
  SIGFPE).
- `ashovf.s` — `ashl`/`ashq` set V on left-shift overflow.
- `fltlit.s`, `ghslit.s`, `vecbic.s` — the F/D/G/H float short-literal decode
  and the vector `bic`/`sll` decode.
- `regress.s` — the fcntl `O_NONBLOCK` translation (guest 0x4 vs Linux 0x800,
  the gdb-hang fix) and directory-read clean EOF.

## 5. Adding a test

Write `tests/NAME.s` following the convention (§4.1), add `NAME` to the
instruction-probe loop in `run.sh`, and confirm `./run.sh` stays green and
`./opcov.sh` climbs. Use `VAX11_UNIVERSE=netbsd` when running a probe directly so
`chmk $4`/`chmk $1` (write/exit) use the expected ABI.

## 6. Known limits of this strategy

Recorded so nobody has to rediscover them. None is scheduled work; each is a
statement of what the tests do *not* establish.

**The oracle is coupled.** Probes are assembled with this project's own
assembler, which shares its ISA table with apsim, so an error in a table both
sides read is invisible to an assemble-then-run test. Partly mitigated —
hand-encoded `.byte` probes, and expected values derived from the architecture
manual, an algebraic identity, or an independently built reference rather than
from apsim's output — but those are per-probe discipline, not a structural
answer. The structural answer is a differential oracle: trace against an
independent VAX implementation (SIMH) and diff register/CC/memory state per
instruction. It is the largest single piece of work anyone could do here, and
worth it only if the goal shifts from "runs VAX Unix correctly" to "provably
faithful VAX ISA" — the evidence for that distinction is in §6.1.

**Opcode coverage is presence, not semantics.** `opcov.sh` measures whether
each opcode executed at least once, and on that axis the ISA is saturated: 385
of 388, the three remainders being `escd`/`esce`/`escf`, which are
two-byte-opcode prefix bytes and cannot be executed. So **"99%" must not be
read as the ISA being 99% verified.** Unmeasured: every opcode against every
addressing mode against every initial condition-code state, operand boundaries
and overlap, branch directions, syscall universe × error class. The
dimensions where defects were actually found — condition codes, addressing
modes, and the kind of exception a fault leaves behind — are pinned by
hand-written probes, but that is depth at points, not breadth.

**Fuzzing reaches the two dependency-free units only.** The image parsers
(`make fuzz`) and the softfloat (`make fuzz-fp`); both found real defects on
their first run. The instruction decoder is not a unit — `exec()` reads and
writes globals, guest memory and signal state — so fuzzing it means extracting
`decode_opnd` the way `apsim_loadparse.c` was extracted, or accepting a much
weaker "did not crash" target. Fuzzing syscall marshalling needs a fake host
backend first, and building that backend is most of the work.

**There is no CI**, because this is a local repository with no remote.
`make check`, `make check-san` and `make check-tsan` are the local equivalents.

**The NetBSD tier is not hermetic.** `tests/netbsd/rescue.sh` depends on host
`hostname`, `/etc/shells`, `/proc`, live PTYs, a fixed TCP port (18099) and
mutable files inside `NBROOT`, so parallel or repeated runs can interfere. It
wants an isolated temp root with cleanup traps and a dynamically allocated
port. Download integrity is already handled (pinned SHA-512 in
`fetch-sets.sh`).

### 6.1 Where the residual risk actually is

Worth stating plainly, because it decides which of the above is worth
attacking. Historically every significant defect surfaced by running real
software, not by synthetic breadth — and the two categories behave differently:

- **ABI fixes changed observable behaviour.** `logname` printed nothing;
  `w` and `uptime` printed garbage load averages; `sysctl -a` was empty;
  `sigaltstack`'s save-and-restore drifted a little further every round.
- **ISA-tail fixes did not.** Floating underflow producing a reserved operand,
  fault restartability, `XFC`'s phantom operand specifier, the vector
  encodings: all correct, all found by reading the architecture, and the
  NetBSD rescue suite passed identically before and after every one of them.

So the remaining risk concentrates in the ABI surface, not the ISA tail. The
cheapest thing that would extend the signal is more real software: the NetBSD
sets carry ~966 installed binaries and the rescue tier exercises about 23.

See [11 — Threat model](11-threat-model.md) for the security posture, or return
to the [index](README.md).
