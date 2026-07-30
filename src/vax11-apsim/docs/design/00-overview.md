# 00 — Overview and architecture

## 1. What apsim is

apsim is an **instruction-level interpreter** for the VAX architecture's user
mode, coupled with an **in-process system-call translator**. It loads a VAX
Unix executable into a simulated 32-bit address space, then fetches, decodes,
and executes that program's VAX instructions one at a time on the host. When
the guest executes a `chmk` (change-mode-to-kernel) instruction — the VAX
system-call trap — apsim does not emulate a kernel entry; it decodes the call
in place and services it by calling the corresponding host Linux system call,
translating arguments, structures, and error numbers across the two ABIs.

The result is that a binary compiled for, say, 4.2BSD VAX in 1983 runs directly
on a 2020s Linux/amd64 machine, with its reads and writes hitting real host
files, its `fork` becoming a real host `fork`, and its floating-point producing
bit-for-bit the values a real VAX would have produced.

apsim is the VAX analogue of a PDP-11 `apout`-style user-mode emulator, and a
sibling of the project's `~/pdp11-bsd28-apsim`. It shares its operand-decode
model and instruction tables with the project's `vax11-as` assembler and
`vax11-das` disassembler (see [10 — Build and testing](10-build-and-testing.md)).

### What it is not

- **Not a full-machine emulator.** There is no emulated MMU (no page tables in
  the VAX sense, no PTEs, no access modes), no PSL privilege bits that matter,
  no SCB/vector dispatch, no interval timer hardware, no console, no disks, no
  network cards. Privileged instructions (`mtpr`, `ldpctx`, `rei`, `chme`,
  `svpctx`, …) are recognized only so the diagnostic can name them; executing
  one faults.
- **Not a sandbox.** The guest runs with the full privileges of the host user.
  `APSIM_ROOT` is a pathname-remapping convenience, not a confinement boundary.
  See [11 — Threat model](11-threat-model.md).
- **Not a JIT.** Every instruction is decoded and dispatched through a C
  `switch` on each execution. On a modern host this still reaches ~100 MIPS,
  which is far faster than the VAXes these binaries were built for.

## 2. The guest/host model

| aspect | guest (VAX) | host (this process) |
|---|---|---|
| word size | 32-bit | 64-bit (LP64) |
| integer byte order | little-endian | little-endian (matches — integer loads are cheap) |
| float word order | PDP-11 "word-swapped" | n/a — floats are handled bit-exactly in software |
| address space | flat 32-bit, `0`..`0x7fffffff` user | a sparse page table in host memory |
| registers | `R0`..`R15`, PSL condition codes | `__thread` C variables |
| a system call | `chmk` instruction | a C `switch` that calls host syscalls |
| a thread (LWP) | a guest thread of control | a real host `pthread` |

The guest's user address space runs `0` to `USRSTACK` (`0x7ffff000`); the stack
grows down from there. The high half (`0x80000000`+) is where apsim places the
NetBSD dynamic linker and anonymous `mmap` regions. Guest addresses are always
32-bit `uint32_t`; the host's own 64-bit pointers never leak into guest-visible
state.

## 3. High-level architecture: two control loops

apsim has two nested loops that matter:

1. **The instruction loop** (`apsim_core.c:exec`). Fetch the opcode at `R[PC]`,
   resolve any escape prefix, look the opcode up in `Optab` (the operand
   signature table), decode each operand per that signature, then `switch` on
   the opcode to the implementation. Between instructions it checks for pending
   signals and, when more than one LWP is live, for a scheduler preemption
   tick. This loop is described in [01](01-guest-machine.md) and
   [02](02-instruction-set.md).

2. **The syscall path** (`apsim_syscall.c:do_syscall`), reached from the `chmk`
   case of the instruction loop. A small coordinator decodes the call number
   (resolving the guest universe), invokes the per-number implementation,
   then applies the shared return/restart policy and commits the result to the
   guest registers. Described in [04](04-syscalls.md).

Everything else — signals, LWP scheduling, image loading, filesystem and I/O
translation, ptrace — hangs off those two loops. The signal and scheduler
machinery in particular is threaded *through* the instruction loop: signals are
delivered at instruction boundaries, and the GIL is handed off at the
preemption tick.

## 4. The translation-unit map

apsim is several separately-compiled C units sharing one header, `apsim.h`.
The split is by subsystem, not by convenience:

| unit | ~lines | responsibility | doc |
|---|---:|---|---|
| `apsim.c` | 265 | `main()`: option/env parsing, universe resolution (`../common/universes.tsv` → flags), install signal handlers, load the image, build the initial stack, enter `exec()` | [07](07-process-loading.md) |
| `apsim_core.c` | 4880 | the machine: guest memory (page table + accessors), the register file and condition codes, the fetch/decode/execute loop, all integer/CISC/control instruction implementations, and the scalar-FP and vector dispatch. Includes the ISA tables (`vaxisa.h`, `vaxfp.h`) — the only unit that does, so `Optab` is a single instance. | [01](01-guest-machine.md), [02](02-instruction-set.md), [03](03-floating-point-vector.md) |
| `apsim_call.c` | 370 | the `calls`/`callg`/`ret` call-frame builder, integer condition-code helpers, packed-decimal primitives, and `editpc` | [02](02-instruction-set.md) |
| `apsim_syscall.c` | 880 | `do_syscall`: the `chmk` dispatcher and coordinator — calling convention, the per-universe remap tables, the ERESTART/restart policy, syscall tracing, and the `switch` skeleton | [04](04-syscalls.md) |
| `apsim_sys_*.inc` | 7500 (14 files) | the case bodies of `do_syscall`'s switch, grouped by theme (core/proc/ipc/socket/fmeta/vm/kqueue/openbsd/lwp/ultrix/bsdext/at/nbmodern/compat) and `#include`d into it — a textual split, not separate units | [04](04-syscalls.md) |
| `apsim_io.c` | 2380 | the kernel-side data translators: guest path/string translation (`hostpath`) and identity mapping (`map_uid`/`map_gid`), directory snapshotting, errno mapping, sockets, `termios`, the shaped `stat`/`statfs`/`statvfs`/`kinfo_proc` writers, `execve` argument gathering, System V IPC structure conversion, `/proc` scanning, kqueue | [08](08-io-filesystem.md) |
| `apsim_signal.c` | 1960 | guest identity/root/brk globals, signal delivery (both ABIs), the host-signal catcher + self-pipe, `sigcontext`/`sigreturn`, per-LWP signal state, the NetBSD native signal trampolines, the ptrace channel, and the `_lwp` park/unpark primitives | [05](05-signals.md), [09](09-ptrace.md) |
| `apsim_lwp.c` | 700 | the global interpreter lock (GIL) and the LWP scheduler: one host thread per guest LWP, park/unpark/wait, LWP creation/exit, and per-LWP signal delivery (`deliver_signals`/`raise_fault`, over the signal state in `apsim_signal.c`) | [06](06-lwp-gil-threads.md), [05](05-signals.md) |
| `apsim_load.c` / `apsim_loadparse.c` | 470 / 150 | `a.out` and ELF image loading (incl. the NetBSD dynamic-linker path), guest-stack construction (argv/envp/auxv/`ps_strings`), and the era/universe scan; the bounds-checked ELF/`a.out` header parser is split into `apsim_loadparse.c` (fuzzed separately) | [07](07-process-loading.md) |

Shared header `apsim.h` carries the host `#include`s, the guest-machine macros
(register indices, page geometry, type widths), the cross-module struct types
(`struct glwp`, `struct dirsnap`, `struct kq`, `struct sigsave`, …), the
file-scope state declared `extern`, and the cross-module prototypes. It does
**not** include the ISA tables `vaxisa.h`/`vaxfp.h` — those are private to
`apsim_core.c`.

The shared ISA material lives in `../common/`, used by all three tools
(as/das/apsim): `instrs` and `instrs.esc` (the opcode tables), `vaxisa.h` (the
operand-signature model and `Optab`), `vaxfp.h` (the softfloat), and `a.out.h`.

## 5. The instruction execution pipeline

One turn of `exec()` (detailed in [01](01-guest-machine.md)) is:

1. **Fetch.** `op = rb(R[PC]++)`. If `op == 0xfd` (ESCD), fetch a second byte
   and form `op = 0x100 | byte` — these are the G/H-floating and vector
   opcodes. If `op == 0xff` (ESCF), form `op = 0x200 | byte` (`bugw`/`bugl`).
2. **Validate.** `Optab[op]` is the operand-signature descriptor, built once at
   startup from the assembler's `instrs` tables by `initoptab`. An entry that
   was never populated (`!od->seen`) means an unimplemented opcode → fault.
3. **Decode operands.** For each of the descriptor's `nargs` operands, call
   `decode_opnd`, which reads the operand specifier byte, dispatches on the
   addressing mode (register, immediate/short-literal, displacement, indexed,
   deferred, autoincrement/decrement), and fills a `struct opnd` with either a
   loaded value (for read/modify operands) or a target address (for write
   operands). The operand's *access class* (read/write/modify/address/branch)
   and *data type* (byte/word/long/quad/F/D/G/H) both come from the table.
4. **Execute.** `switch (op)` to the implementation, which reads its operands'
   loaded values, computes the result, writes it back through `store_opnd`, and
   sets the four condition codes `CC_N/CC_Z/CC_V/CC_C`.
5. **Between instructions.** Check `SigRaised` and deliver a pending signal if
   one is now deliverable; on the preemption tick, hand off the GIL so a
   sibling LWP can run.

The elegance is that the operand-decode model is *data-driven by the same table
the assembler uses*. There is one generic decoder; each instruction's operand
count, access classes, and data types are read from `Optab`, so the instruction
implementations only deal in already-decoded values and targets.

## 6. The system-call path

The `chmk` instruction's case calls `do_syscall(code, argbase)` where `argbase`
points at the guest argument list. The coordinator (see [04](04-syscalls.md)):

1. resolves an *indirect* syscall (`chmk $0` with the real number in arg 0);
2. traces the entry if `-s`;
3. normalizes the number through the active universe's **remap table** (so the
   switch always sees apsim's canonical numbering), then dispatches through a
   ~320-case `switch` whose case bodies are `#include`d from 14 topical
   `apsim_sys_*.inc` fragments. The **same number means different calls in
   different guests** — 13 is `time` on historic BSD but `fchdir` on NetBSD; 62
   is `fstat` on 4.2 but `getfsstat` on OpenBSD — which the tables plus the
   universe flags (`Knetbsd`, `Kopenbsd`, `K44`, `Knet2`, `Kv8`, `Ksys3`,
   `Kern`, …) resolve;
4. each case decodes its arguments with `sysarg`, performs the host call
   (dropping the GIL around anything that can block), translates any structures
   and the errno, and reports a result;
5. the coordinator (`syscall_finish`) then either restarts the call (backing
   `R[PC]` up to the `chmk`) if a blocking call was interrupted by a signal
   that must be transparent, or commits `R0`/`R1` and the carry (error) flag
   and traces the result.

Structure translation — laying a host `struct stat` out as the guest's
`struct stat`, converting a guest `struct sockaddr`, byte-swapping a `termios`
flag word between guest and host encodings — lives in `apsim_io.c`.

## 7. Concurrency in one paragraph

A guest that uses NetBSD LWPs (kernel threads) gets **one real host `pthread`
per guest LWP**, all sharing the one guest address space. A **global
interpreter lock** (the GIL, `apsim_lwp.c`) ensures exactly one host thread
interprets guest instructions at any instant, which keeps apsim's own data
structures race-free without fine-grained locking. The GIL is dropped around
any blocking host syscall and at a periodic preemption tick, so a thread parked
in the kernel lets a sibling run. The per-LWP CPU context — `R[]`, the
condition codes, the signal mask — lives in `__thread` storage, so a "context
switch" is just which host thread holds the GIL. This is [06](06-lwp-gil-threads.md).

## 8. Startup

`main()` (`apsim.c`) parses `-s`/`-t` and a set of `APSIM_*` environment
variables (root directory, kernel era, UID/GID, network/ptrace opt-ins, trace
directory, opcode-coverage file), installs the host signal catchers, initializes
the tracer and LWP-1 state, builds `Optab` (`core_init`), loads the image
(`load_image` → `a.out` or ELF), constructs the initial guest stack (argv,
envp, and for NetBSD the auxv and `ps_strings`), seeds `R[SP]/R[FP]/R[AP]` and
`R[PC]`, takes the GIL, and calls `exec()`. This is [07](07-process-loading.md).

## 9. Glossary

- **chmk** — "change mode to kernel", the VAX supervisor-call instruction (also
  `chme`/`chms`/`chmu` for other modes). apsim intercepts `chmk` as the syscall
  trap. The call number is in `R0`; historically it is also the operand.
- **Optab** — the operand-signature table (`struct opdef Optab[]`), one entry
  per opcode, giving the mnemonic, operand count, and per-operand access class
  and data type. Built from the assembler's `instrs` tables so the emulator and
  assembler agree by construction.
- **operand access class** — read (`ACCR`), write (`ACCW`), modify (`ACCM`),
  address (`ACCA`), or branch (`ACCB`); tells the decoder whether to load a
  value or compute a target.
- **data type** — `TYPB/TYPW/TYPL/TYPQ` (byte/word/long/quad) and
  `TYPF/TYPD/TYPG/TYPH` (the four floating formats); tells the decoder how many
  bytes an operand spans and how to interpret it.
- **LWP** — Light-Weight Process, NetBSD's kernel-thread primitive; one guest
  thread of control.
- **GIL** — Global Interpreter Lock; the single lock host threads take turns
  holding so only one interprets guest code at a time.
- **universe / era** — which guest OS ABI is in force, defined in
  `../common/universes.tsv` (the single source of truth shared with ld/as/libc;
  ld stamps a universe's id as `__univ`). `Kern` = 7/30/41/42/43 names the pre-4.4
  BSD era; from 4.4 on a dedicated flag governs — `Knet2` (Net/2, Reno), `K44`
  (4.4/Lite1/Lite2), `Knetbsd` (NetBSD 1.2-10), `Kopenbsd`/`Kobsd64` (OpenBSD
  2.7-5.8) — alongside `Kv8` (Research 8-10), `Kultrix`, `Ksys3`/`Ksvr2`. The
  universe selects syscall meanings, the directory on-disk format, and struct
  layouts.
- **softfloat / `Vfp`/`Hfp`** — the bit-exact software VAX floating point;
  `Vfp` is the 64-bit-significand internal form used for F/D/G, `Hfp` the
  128-bit form for H. No host `float`/`double` is ever used in emulation.
- **APSIM_ROOT** — a host directory that guest absolute paths are resolved
  under, so a bundled guest root filesystem can be presented; a convenience,
  not a jail.
- **ps_strings / auxv** — the NetBSD process-startup structures apsim builds on
  the guest stack so a native NetBSD `crt0`/`ld.elf_so` starts correctly.

Continue with [01 — The guest machine](01-guest-machine.md).
