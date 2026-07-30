# apsim — a user-mode VAX simulator

`apsim` (`vax11-apsim`) runs unmodified VAX Unix binaries on a modern
little-endian LP64 Linux host: it interprets VAX *user*-mode instructions and
translates the guest's `chmk` (change-mode-to-kernel) system calls into host
system calls in the same process, resolving guest paths under a bundled root
directory. It spans the whole VAX Unix lineage — 32V and 3BSD through
4.1/4.2/4.3 BSD, 4.3-Reno/Net-2, 4.4BSD, Research UNIX 8-10, System III and
System V R2, Ultrix-32 — and the ELF32 descendants that share the instruction
set and `chmk` ABI: **NetBSD/vax** (1.2 through 10, static and dynamically-linked
via `ld.elf_so`) and **OpenBSD/vax** (2.7-5.8, all-static). The set of universes
is defined once in [`../common/universes.tsv`](../common/universes.tsv) and shared
with the assembler, linker, and libc.

**Ultrix — works, across 1.0, 1.1, 1.2, 2.0, 3.0 and 4.5.** Ultrix-32 is 4.2BSD-lineage:
the same `a.out`, the same instruction set, and a syscall interface that is 4.2
with DEC's own additions bolted on above it. Five calls were missing, all of them
DEC additions that Ultrix numbers for itself. They are implemented now under
`VAX11_UNIVERSE=ultrix` — a 4.2BSD base plus this handful. The numbers are from
each distribution's own `syscall.h`, not inferred:

| | | |
|---|---|---|
| System V IPC | 151–157, 159 | `msgctl`/`msgget`/`msgrcv`/`msgsnd`/`semctl`/`semget`/`semop` — DEC gives each its own number where System V R2 multiplexes them through `msgsys`/`semsys` at 49/53. Both doors reach the same host System V IPC. `shmsys` is the exception DEC left multiplexed, moved to 159 |
| `uname` | 158 | the `utsname` struct, which Ultrix gives its own number instead of routing through System III's `utssys`. Its five fields are `SYS_NMLN` = **32** bytes each, not the 9 of early System V |
| `plock` | 160 | `EPERM`, as at System V's 45 — an unprivileged guest cannot lock itself in memory |
| `lockf` | 161 | System V record locking, onto host `fcntl` — note `l_whence` is `SEEK_CUR`, so the region starts at the *current* offset |
| `ustat` | 162 | free blocks and inodes. Ultrix's `struct ustat` is 526 bytes, not the classic System V shape: `f_fname` is 512 wide here, not 6 |
| `getmnt` | 163 | what `df` uses — 4.2BSD had no `statfs`, so DEC added this instead. Answers from the host `statvfs`, as one filesystem. 3.0 added a *mode* argument; mode 0 is the older call, which 2.0's `df` passes |
| `getdirentries` | 164 | 4.2 read directories with `read()`; Ultrix added this call, and its `getwd()` uses it — which is why `pwd` was the first thing to fail |
| `exportfs` | 168 | new in 2.2. **Refused with `EPERM`** — apsim has no NFS server for a client to reach, and unlike the domain name there is no read-back that would make a discarded call self-consistent, so success would be a claim rather than a simplification |
| `getdomainname` | 169 | answers from `APSIM_DOMAIN`; `setdomainname` (170) is accepted and discarded |
| `sigpending` | 171 | the signals that are blocked *and* pending, from apsim's own `Pending[]` and per-LWP mask |
| `setsid` | 172 | the same call NetBSD reaches at 147 |
| `setsysinfo` | 257 | accepted and discarded — unlike `exportfs`, everything it sets is read back through `getsysinfo`, which answers from apsim's fixed view, so nothing a guest sets comes back changed |
| `getsysinfo` | 256 | new in 3.0. By 4.x the startup code asks for `GSI_PROG_ENV` before `main()`, so without it *every* 4.5 binary stops before doing anything |

Measured by running every command binary in `/bin`, `/usr/bin`, `/usr/ucb` and
`/etc` and counting the ones that hit an unimplemented call. Two things that
number does *not* catch, both worth stating because both actually bit:

- A program that gets an answer it dislikes and exits politely counts as a
  pass. 2.0's `df` did exactly that — it called `getmnt` with a mode of 0, was
  refused, and printed "cannot get mount info" — and the sweep scored it clean.
- A binary the sweep cannot *read* is untested, not passing. The uucp set ships
  mode `0111`, execute-only, and an earlier version of the sweep skipped those
  silently — understating the denominator by ten on 1.0 and nine on 3.0. It now
  names anything it had to skip.

The counts are a floor, not a guarantee.

| release | base | result |
|---|---|---|
| Ultrix-32 1.0 (1984) | plain 4.2BSD | **227 of 227** |
| Ultrix-32 1.1 (1985) | plain 4.2BSD | **250 of 250** |
| Ultrix-32M 1.2 (1986) | + System V IPC, `uname` | **114 of 114** † |
| Ultrix-32 2.0 | + `getdirentries`, `getmnt` | **271 of 271** |
| Ultrix-32 2.2 (1987) | + `exportfs` | **306 of 306** ‡ |
| Ultrix-32 3.0 | + 4.3BSD features, POSIX | **337 of 337** |
| ULTRIX 4.0 (1990) | + audit, multiprocessor calls | **404 of 404** |
| Ultrix-32 4.5 | 4.3BSD | **209 of 209** § |

§ 4.5 reads 209 of 209 only because the four calls it used to miss are now
*answered* — with `EPERM`. `chfn`, `chsh`, `startcpu` and `stopcpu` still do
not do their jobs; `chfn` now prints `audcntl: Not owner` and gives up, which
is what it would do on real hardware for a non-root user, rather than dying on
an unimplemented syscall. Fidelity improved, capability did not. The metric
counts calls that fall through to the dispatcher's default, so answering "no"
moves the number exactly as much as answering "yes" — worth knowing before
reading any row in this table as a measure of what works.

‡ 2.2's one new call, `exportfs`, is *not* exercised by that 306: its only
caller is `mountd`, which checks for root, finds it is not, and exits after
three syscalls. A clean sweep means nothing called it, not that it works.

Ultrix **4.2** is absent from that table on purpose: bitsavers has only its
Unsupported tape, which is optional software — APL, Franz LISP, Icon, INGRES,
RCS, the games, the X11 clients — with no root filesystem and no `syscall.h`,
so it cannot date a single number. It makes a good corpus regardless, and an
unusual one: **253 of 253** of its command binaries run, including `units`,
which converts furlongs/fortnight to miles/hour as `3.720238e-04` — real
softfloat arithmetic, and exactly 0.125/336.

† 1.2's media are 38 RX50 floppies holding subset kits, not a root filesystem:
`/bin/sh`, `echo`, `date` and `pwd` are on none of them, so its 114 is a smaller
and less representative sample than the others. The images themselves are
complete — every sector reads, and the kernel on them identifies itself as
`Ultrix V1.2 System #1: Wed Feb 19 22:14:52 EST 1986`.

`uname` reports release `4.5`; set `APSIM_ULTRIX` to report another.

1.0 and 1.1 are the useful control. Their `syscall.h` is byte-identical to
4.2BSD's — one SHA-256 covering all three files — so it stops at 150 and defines
none of the five above; there is not even a `uname` binary in `/bin`. The only
call either needed was `vadvise` (72), which is 4.2's own paging hint and not a
DEC addition at all; its one caller is `fp`, the 1983 Backus FP interpreter,
which now runs (`+:<2,3>` → `5`).

1.2 is where that stops being true, and it took having 1.2 to see it: the
additions arrive in **two** steps rather than one. 1.2 brings the System V IPC
calls and `uname` 158; 2.0 adds `getdirentries`, `getmnt` and the domain-name
pair. Its header is DEC's own — `@(#)syscall.h 1.3 (ULTRIX) 6/28/85` above the
Berkeley line it derives from — where 1.1 shipped that Berkeley line untouched.

See [`docs/syscalls/`](docs/syscalls/) for the numbers themselves, per
universe, with provenance — and for the tools that get the distributions
back out of a tape or disk image.

Beyond Ultrix, the same sweep was run against every universe apsim claims.
It found 41 numbers that fell through to the dispatcher's default; 34 are now
answered. The additions worth naming: `sbrk` (69) returns the old break the way
an allocator needs, `mincore` (78) reports residency and — the useful half —
`ENOMEM` for an unmapped range, and on the NetBSD side `mkfifo`, `mkfifoat`,
`mknodat`, `fdatasync`, `fsync_range`, `preadv`/`pwritev`, `dup3`, `futimens`,
`posix_fallocate`, `uuidgen`, `sched_yield`, `__sigpending14`, the
`__posix_chown` family and `__posix_rename`. Fourteen privileged calls —
`mount`, `reboot`, `chroot`, `settimeofday`, the quota and `mlock` families —
answer `EPERM` rather than `ENOSYS`, because the call exists and it is
privilege that is missing. The seven left are listed in
[`docs/syscalls/`](docs/syscalls/).

**All 31 of DEC's additions are now answered** — `docs/syscalls/gaps.py` checks
that and reports anything that would fall through to a silent `ENOSYS`. Ten of
the 31 are answered by *refusing*, on purpose, and that is not the same as
implementing them: the NFS server group (165–168), the audit subsystem
(252/253, new in 4.0), the multiprocessor pair (254/255, also 4.0), and the
two undocumented UTC calls (233/234, the only numbers 4.5 adds over 4.0). `startcpu` and `stopcpu` are the commands whose entire job is
the privileged call of the same name; apsim has no CPUs to start or stop, and
pretending otherwise would be worse than the error. That is why `chfn`, `chsh`,
`startcpu` and `stopcpu` still do not work on 4.5 — the calls are answered now,
but answered "no".

The set is gated on the universe, because the range is **not** free
elsewhere: NetBSD numbers 151–170 for its own calls, and Ultrix carries the
System V calls *individually* at 151–159 (`msgctl`, `msgget`, `semop`,
`shmsys`…) where System V R2 multiplexes them through
`msgsys`/`semsys`/`shmsys` at 49/53/52. The two numbering schemes must not be
conflated, and the gate is what keeps them apart.

> One trap worth naming, since the vendor header lays it out ready to spring:
> Ultrix 4.x also ran on MIPS DECstations, and its `syscall.h` gives that port a
> *different* set of numbers behind `#ifdef __mips` — `uname` 179,
> `getdirentries` 159, `get`/`setdomainname` 165/166. The VAX arm keeps
> 158/164/169/170 and spends 159 on `shmsys`. The two blocks sit adjacent with
> no release number in sight, so the MIPS set reads convincingly as a later
> revision of the VAX one. It is not, and adopting it would put `setdomainname`
> on VAX 4.x's `mount`.

> **The name.** `apsim` began as *a.out program simulator*, and that reading
> went out of date the day it started running NetBSD ELF binaries. Read it now
> as **application simulator**, which is both accurate and the more useful of
> the two: it names the category. Simulating an *application* — user-mode
> instructions, with something standing in for the kernel at the syscall
> boundary — is a different undertaking from simulating a *machine*, with an
> MMU, privileged state and devices. That distinction is the first thing this
> document says and the thing every design decision below follows from, so the
> name saying it too is worth keeping. Compare QEMU's user mode against its
> system mode, or this against SIMH.

There is no emulated MMU, privileged processor state, device model, or guest
kernel: apsim emulates VAX user mode and stands in for the kernel at the syscall
boundary. Built alongside `das` in the
[vax11-xdev toolchain](../../README.md) (provenance in
[NOTES.md](../../NOTES.md)); its operand decoder is driven by the assembler's own
`as/instrs` operand-signature table, so every instruction's operand count /
access class / data type is exactly what `as` and `das` use.

## Build / run

    make                                   # -> ../../bin/vax11-apsim
                                           # (or `make` at the repo root for as/das too)
    vax11-apsim [-s] [-t] program [args...]
      -s   trace each syscall
      -t   trace each instruction

## Configuration

All configuration is by environment variable:

| variable | meaning |
|---|---|
| `APSIM_ROOT`   | guest-root directory; guest absolute paths resolve under it |
| `APSIM_ENV`    | guest environment, `\|`-separated (default `TERM`/`HOME`/`PATH`) |
| `VAX11_UNIVERSE` | emulated-kernel universe (any name/alias in [`universes.tsv`](../common/universes.tsv)): `auto` (default) `32v` `3bsd` `bsd41` `bsd42` `bsd43` `net2` `bsd44` `v8`…`v10` `sys3` `svr2` `ultrix` `netbsd`/`netbsdaout`/`netbsd15elf` `openbsd`/`openbsd64` |
| `APSIM_DIRFMT` | directory `read()` format override: `16-byte` (V7/4.1) or `4.2` (FFS) |
| `APSIM_UID` / `APSIM_GID` | guest credentials as the guest sees them (stat ownership, `getuid`); does **not** change host credentials |
| `APSIM_NET`    | enable BSD sockets (`AF_UNIX` + `AF_INET`); off by default (real host network access) |
| `APSIM_PTRACE` | enable the cooperative ptrace debug channel (for a guest `gdb`/`adb`); off by default |
| `APSIM_EPOCH`  | fixed base time for reproducible runs |

Diagnostics: `APSIM_DBG=N` (syscall/open logging), `APSIM_WATCH=0xADDR` (report
writes into `[ADDR,ADDR+4)` with the faulting PC), `APSIM_DET=1` (fixed
`time()`/`getpid()`), `APSIM_TRACEDIR=dir` (one `-s`/`-t` trace file per process),
`APSIM_LWPDBG=1` (LWP/fork/ptrace lifecycle), `APSIM_OPCOV=file` (opcode-coverage
report at exit). On any fault, halt, or unimplemented op a recent-PC ring (last
16 PCs) is dumped for post-mortem diagnosis.

## Capabilities

apsim runs real software end to end, not just probes:

- **4.1BSD** — genuine 1981 tape binaries: `sh` with multi-stage pipelines, the
  coreutils, `printf`'s full VAX packed-decimal `editpc` path, and floating-point
  formatting that matches the host C library; plus the tape `/usr/games/rogue`
  under real `termcap`/curses.
- **NetBSD 10/vax** — the statically-linked `/rescue` toolset and, with the base
  system extracted as the guest root, the **dynamically-linked userland** via
  `ld.elf_so`: `sh`/`ksh`/`csh`, `awk`/`sed`/`grep`/`find`, full-screen `nvi`,
  `ps`, `tar`/`gzip`/`bzip2`/`xz`/`pax`, `tail -f` (kqueue) — and the real
  multithreaded C++ **`gdb` 11**, which drives the ptrace channel to debug a
  target through `starti`/`stepi`/`continue`.
- **OpenBSD 5.4/vax** — genuine (all-static) `/bin` and `/sbin`: `ls`/`ls -l`,
  `cat`, `pwd`, `df`/`df -h`, `ps -ax`/`aux`, `sysctl`, `mount`, `expr`, `kill`,
  `md5`/`sha256`/`cksum`, and the rest of the base userland that a user-mode
  simulator can serve. OpenBSD renumbered its syscalls and reshaped its structs
  (the 112-byte 5.4 `stat`, the 562-byte `statfs`, the 608-byte `kinfo_proc`),
  all handled by its own remap table and shaped marshallers.

Supporting all of that:

- **CPU** — the scalar integer / EIS / character-string / bit-field instruction
  set, packed decimal (`cvtlp`/`editpc`/…), the vector instructions, and
  bit-exact softfloat floating point (F/D/G/H; no host FP is used).
- **Universes** — the `a.out` eras (V7/3BSD/4.1/4.2/4.3, auto-detected by
  scanning the image), 4.3-Reno/Net-2 and 4.4BSD, Research UNIX 8-10, System III
  and System V R2 (with SysV IPC), Ultrix-32, and the ELF worlds NetBSD/vax and
  OpenBSD/vax. Each renumbering universe is a data table applied before dispatch,
  so a call can never fall through to an older era's handler by accident.
- **Process model** — guest `fork`/`execve`/`wait` are real host operations, so
  the guest's process table *is* the live host processes; `shmat` shared memory
  and LWP threads share guest pages for free.
- **Threads** — each guest LWP is a real host thread behind a CPython-style
  global interpreter lock (GIL).
- **Signals & job control** — both signal ABIs (4.1 `ssig`, 4.2 `sigvec`) and
  the NetBSD native signal frame, per-LWP signal routing, and full foreground
  job control through a controlling pty.

For the architecture behind these, see the
**[design documentation](docs/design/00-overview.md)** (a 13-part set). For the
development history and the bug hunts along the way, see
**[docs/history.md](docs/history.md)**, which also carries the table of closed
work by commit. For the limits that are settled — by-design boundaries,
environment caveats, out-of-scope ideas — see
**[docs/design/12-boundaries.md](docs/design/12-boundaries.md)**, and for what
the test suites do and do not establish, the closing section of
**[docs/design/10-build-and-testing.md](docs/design/10-build-and-testing.md)**.

## Platform contract

apsim targets a **little-endian, LP64 Linux host with glibc**, built by GCC or
Clang; it is not portable ISO C or broadly portable POSIX. The mechanical half
of that contract is enforced at compile time by `_Static_assert`s in `apsim.h`
(8-bit bytes, exact-width 32/64-bit integers, LP64 pointers/longs, 64-bit
`off_t`, two's-complement, little-endian), so an unsupported build fails with a
clear message instead of miscompiling. The interpreter additionally **requires**
`-fwrapv` and `-fno-strict-aliasing` (see the Makefile's `APSIM_SEMANTIC`).

Two behaviors depend specifically on the Linux/glibc target:

- **Guest `fork` from a multithreaded guest** calls host `fork()` while sibling
  LWP threads may exist and the child keeps running the interpreter — calling
  `malloc`, stdio, and pthread routines that are not async-signal-safe in the
  window before a guest `exec`. The fork child reinitializes the pthread objects
  it inherited. This is safe under glibc's `fork`/pthread implementation but is
  not portable POSIX; another libc would need `pthread_atfork` handling or a
  serialize-and-reconstruct process model.
- **Host integration** uses Linux facilities directly — `/proc`, `prctl`,
  `getdents64`, abstract `AF_UNIX` sockets, `SO_PEERCRED`, `getrandom`, `pipe2`,
  `SIGSTKFLT`, and monotonic-clock condition variables. Porting to another OS
  would mean isolating these behind a host interface, not scattering `#ifdef`s.

## Security — not a sandbox

apsim runs the guest **with the full privileges of the host process/user**.
Guest `chmk` syscalls become real host syscalls, guest `fork` is a real host
`fork`, and guest file operations act on real host files — a guest can do
anything the invoking user can. apsim provides **no isolation or confinement**.
Run only guest binaries you trust, exactly as you would trust any native program.

`APSIM_ROOT` is a path-remapping **convenience** (so a bundled userland finds
`/bin`, `/etc`, `/lib`…), **not** a security boundary: `..`, an intermediate
symlink, or a relative path resolved against the host CWD can reach outside it,
and a guest can open any host path directly. To run untrusted guests, wrap the
whole apsim process in a real OS sandbox (a container, `bwrap`, seccomp, a
dedicated unprivileged uid, a VM).

The interpreter and syscall layer *are* hardened against a buggy or hostile
guest crashing or corrupting the host process — guest-driven host allocations are
size-capped and NULL-checked, `a.out`/ELF header and segment sizes are
range-checked against the file, and integer-divide overflow (`INT_MIN / -1`) is
trapped in-emulator rather than raising a host `SIGFPE` — but that protects
apsim, not the host from the guest. See
**[docs/design/11-threat-model.md](docs/design/11-threat-model.md)**.

## Limitations

- **No file `mmap`** for the `a.out` universes — faithfully so: `smmap()` was
  `#ifdef notdef` in both 4.2 and 4.3, so returning `EINVAL` matches the real
  kernels. NetBSD `mmap`(197) *is* implemented (anonymous + file-backed) for the
  ELF world, which is what `ld.elf_so` needs.
- **No per-page memory protection**: guest memory is a uniform sparse space that
  never faults (unmapped reads are 0, writes allocate), so there is no SIGSEGV
  path, and `SHM_RDONLY`/`mprotect` are honored as fictions (reads are correct,
  stores are not trapped).
- **Privileged/kernel syscalls** (`mount`, `reboot`, `chroot`, quotas, the real
  kernel `ptrace`, …) return errors, as they would for an unprivileged process.
- Because a guest stop is realized as a host `SIGSTOP`, a `wait`-ing guest parent
  always sees stop signal `17`, even when the trigger was `TSTP`/`TTIN`/`TTOU`
  (the originating guest signal can't cross the real-`fork` boundary in the wait
  status).

## Provenance / license

The 4.1BSD-derived runtime content this simulates falls under the Caldera
ancient-Unix license. See [NOTES.md](../../NOTES.md) for the toolchain's exact
source provenance.
