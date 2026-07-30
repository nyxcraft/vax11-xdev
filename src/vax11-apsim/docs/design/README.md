# apsim design documentation

`apsim` (`vax11-apsim`) is a user-mode VAX simulator: it runs unmodified VAX
Unix `a.out` and ELF binaries — from 32V and 3BSD through 4.1/4.2/4.3 BSD,
4.3-Reno/Net-2, 4.4BSD, Research UNIX 8-10, System III, System V R2, Ultrix-32,
and the ELF descendants NetBSD/vax (1.2-10) and OpenBSD/vax (2.7-5.8) — on a
modern little-endian LP64 Linux host, by interpreting VAX machine instructions
and translating the guest's `chmk` (change-mode-to-kernel) system calls into
host system calls in the same process. The universes are defined once in
`../common/universes.tsv`, shared with the assembler, linker, and libc.

This is not a full-machine simulator. There is no emulated MMU, no privileged
processor state, no device model, and no separate guest kernel. apsim emulates
the VAX *user* mode and stands in for the kernel at the syscall boundary. That
choice shapes everything else in the design.

The source is dense and heavily commented at the point of each decision; these
documents give the structure those comments assume. Read the overview first.

## Contents

- [00 — Overview and architecture](00-overview.md) — what apsim is, the
  guest/host model, the translation-unit map, the two big control loops
  (instruction dispatch and syscall dispatch), and a glossary.
- [01 — The guest machine: memory, registers, decode, execute](01-guest-machine.md)
  — the page-tabled guest address space and its accessors, the register file
  and condition codes, the fetch/decode/execute loop, and the operand-decode
  model driven by the assembler's own instruction table.
- [02 — Instruction set implementation](02-instruction-set.md) — integer ALU,
  the CISC string/decimal/bit-field/queue instructions, control flow, the
  `calls`/`callg`/`ret` call frames, packed decimal, and `editpc`.
- [03 — Floating point and the vector unit](03-floating-point-vector.md) — the
  bit-exact F/D/G/H softfloat (`vaxfp.h`), its internal `Vfp`/`Hfp` forms,
  pack/unpack/round, the scalar FP dispatch, and the vector processor.
- [04 — System calls](04-syscalls.md) — the `chmk` dispatcher, the shared
  coordinator (result commit, ERESTART/restart policy, tracing), the kernel
  universes and how syscall numbers are disambiguated, argument decoding,
  and guest/host structure translation.
- [05 — Signals](05-signals.md) — 4.1 `ssig` one-shot vs 4.2 reliable
  `sigvec`, the host-signal catcher, delivery between instructions via the CPU
  call convention, `sigcontext`/`sigreturn`, per-LWP signal state, and the
  NetBSD native trampolines.
- [06 — LWPs, the GIL, and threading](06-lwp-gil-threads.md) — one host
  pthread per guest LWP, the global interpreter lock, park/unpark/wait,
  multithreaded `fork`, and per-LWP signal routing.
- [07 — Process loading and startup](07-process-loading.md) — `a.out`
  (OMAGIC/NMAGIC/ZMAGIC) and ELF (with the `ld.elf_so` dynamic interpreter)
  image loading, stack construction (argv/envp/auxv/`ps_strings`), `execve`,
  and era/universe auto-detection.
- [08 — I/O and the filesystem view](08-io-filesystem.md) — directory
  snapshotting and the two on-disk formats, pathname remapping under
  `APSIM_ROOT`, errno translation, terminal/`termios` translation, sockets,
  System V IPC, `/proc` scanning, and kqueue.
- [09 — The cooperative ptrace channel](09-ptrace.md) — how one guest process
  debugs another without a host-kernel `ptrace`.
- [10 — Build system and test framework](10-build-and-testing.md) — the
  compiler flags that are required for correctness vs diagnostic, and the
  probe suite, opcode-coverage tooling, and build-flag tripwires.
- [11 — Threat model](11-threat-model.md) — what apsim is and is not from a
  security standpoint.
- [12 — Permanent boundaries and non-goals](12-boundaries.md) — by-design
  limits, environment caveats, and out-of-scope ideas that keep coming up.

These describe what apsim *does*. What it deliberately does **not** do lives in
[12 — Permanent boundaries and non-goals](12-boundaries.md); what the tests do
and do not establish is the closing section of
[10 — Build system and test framework](10-build-and-testing.md). The sources
carry no `TODO`/`FIXME` markers, and there is no separate work tracker — an
item is either done, or written down in one of those two places as a limit.

## Conventions used throughout

- **guest** = the emulated VAX program (32-bit, big-endian *word order* in the
  floating formats but little-endian integers); **host** = this Linux process.
- Source references are given as `file:function` (e.g. `apsim_core.c:exec`).
  Line numbers drift; function and struct names are stable anchors — so these
  documents never cite a line number.
- Inline code and data-layout blocks are **illustrative sketches, not the
  authoritative source**: they show the shape of an algorithm, contract, or
  struct layout — often simplified, eliding error paths — to make the prose
  concrete. The code is the source of truth, so a sketch is updated only when
  the *contract* it illustrates changes, not on every refactor. New material
  should favour contracts, invariants, module ownership, concurrency rules,
  guest/host translation semantics, and failure behaviour over transcribing a
  function body; a body is worth quoting only when the algorithm itself is the
  point (as with `gil_yield`'s hand-off or the native signal-frame layout).
- "the kernel" means apsim's own syscall/signal/scheduler code — there is no
  separate guest kernel image.
