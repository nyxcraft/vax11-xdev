# apsim — a user-mode VAX simulator for genuine 4.1BSD binaries

`apsim` runs classic 4.1BSD VAX `a.out` binaries (0407/0410/0413) directly on
a modern LP64 Linux host, in the spirit of `~/pdp11-bsd28-apsim` and of
user-mode personalities like `qemu-user`: VAX user-mode instructions are
emulated, 4.1BSD `chmk` syscalls become host syscalls, and guest paths
resolve inside a bundled root directory.

Built alongside `das` in the [vax11-unix-xdev toolchain](../../README.md)
(provenance in [NOTES.md](../../NOTES.md)): like `das`, its operand decoder is driven by the assembler's own
`as/instrs` operand-signature table rather than hand-transcribed, so every
instruction's operand count / access class / data type is exactly what `as`
itself uses.

## Build / run

    make usr/bin/vax-bsd41-apsim        # or `make all`
    vax-bsd41-apsim [-s] [-t] program [args...]
      -s   trace each syscall
      -t   trace each instruction

    APSIM_ROOT   guest-root directory (guest absolute paths resolve under it)
    APSIM_ENV    guest environment, '|'-separated (default TERM/HOME/PATH)
    APSIM_KERNEL emulated-kernel: auto (default) | v7 | 3bsd | 4.1 | 4.2 | 4.3 | sys3 | svr2
    APSIM_DIRFMT directory read() format override: 16-byte (V7/4.1) or 4.2 (FFS)
    APSIM_NET    set to enable BSD sockets (AF_UNIX + AF_INET); off by default

## Threat model — not a sandbox

apsim runs the guest **with the full privileges of the host process/user**.
Guest `chmk` syscalls become real host syscalls, guest `fork` is a real host
`fork`, and guest file operations act on real host files.  A guest program can
therefore do anything the invoking user can do; apsim provides **no isolation
or confinement**.  Run only guest binaries you trust, exactly as you would trust
any native program you execute.

`APSIM_ROOT` is a path-remapping **convenience** (so a bundled userland finds
`/bin`, `/etc`, `/lib`…), **not** a security boundary: a guest path such as
`/../../etc/passwd`, an intermediate symlink, or a relative path resolved
against the host CWD can reach files outside the root, and even without that the
guest could open any host path via ordinary syscalls.  If you need to run
untrusted guests, wrap the whole apsim process in a real OS sandbox
(a container, `bwrap`, seccomp, a dedicated unprivileged uid, a VM) — that is
where confinement belongs, not inside the emulator's path layer.

The interpreter and syscall layer are nonetheless hardened against a *buggy or
extreme* guest crashing or corrupting the host process: guest-driven host
allocations are size-capped and NULL-checked, iovec/`a.out`/ELF sizes are
range-checked against the file, and integer-divide overflow (`INT_MIN / -1`) is
trapped in-emulator rather than raising a host `SIGFPE`.

## Status

Verified running genuine 1981 4.1BSD VAX binaries straight off the tape
(`~/bsd/tuhs/4.1/extract/bin`): `basename`, `wc`, `sum`, `uniq`, `sort`,
`tr`, `tail`, `rev`, `od`, `tsort`, `touch`, `tty`, and programs compiled by
this toolchain's own `cc`.  `printf` works through the full VAX
packed-decimal path — `cvtlp` + `editpc` with the real edit-pattern
operators, plus `emodd`/`ashp`/`addp4`/`movp` for the floating path — for
`%d`/`%s`/`%c`/`%o`/`%x` **and** `%f`/`%e`/`%g` (precision, field width,
negatives, large magnitudes all match the host C library exactly).
Floating-point arithmetic and formatting are both correct.

**CPU**: the general register/addressing-mode set (all modes incl. indexed
and immediate/absolute), two- and three-operand integer arithmetic/logic,
the EIS (`mul`/`div`/`ash`/`emul`/`ediv`/`acb`/`aob`/`sob`), variable
bit-field instructions (`bb*`/`extv`/`insv`/`ffs`, register- and memory-based),
character/block ops (`movc3`/`movc5`/`cmpc3`/`locc`/`skpc`), `case`,
`calls`/`callg`/`ret` with a CPU-exact call frame, `chmk`, and packed
decimal (`cvtlp`/`cvtpl`/`movp`/`addp4`/`ashp`/`editpc`).

**FP**: F/D format conversion to/from host double, the arithmetic/compare/
convert/`poly`/`emod` ops.

**Syscalls**: files (open/close/read/write/readv/writev/creat/lseek/unlink/
link/symlink/readlink/access/chmod/fchmod/chown/fchown/utime/utimes/stat/lstat/
fstat/dup/dup2/chdir/umask/truncate/ftruncate/mkdir/rmdir/mknod/rename/fsync/
flock), **directory reading** (`read()`
on a directory fd, snapshot at `open()` into the guest's on-disk format --
V7/4.1 16-byte records by default, 4.2 `struct direct` blocks with
`APSIM_DIRFMT=4.2`), **process creation via real host
fork — fork/execve/wait/wait3/pipe**, **job control** (process groups via
`getpgrp`/`setpgrp`, tty foreground group via `TIOCGPGRP`/`TIOCSPGRP`, async
`SIGCHLD`, and the stop/continue signals with correct default actions), ids,
time/gettimeofday/ftime, interval timers
(`alarm`/`setitimer`/`getitimer`, ITIMER_REAL), `getrusage`, `profil` (no-op),
`sbrk`,
**signal delivery** (both
4.1 one-shot `ssig` and the 4.2 reliable `sigvec`/`sigblock`/`sigsetmask`/
`sigreturn` API — handlers run on the guest stack via the CPU call convention,
with a real `struct sigcontext` passed as `scp`, per-signal masking, and the
interrupted context restored on return; `kill`/`pause`/`alarm` too), and the
gtty/stty/ioctl `sgttyb` terminal model mapped onto host termios.  The
genuine tape `/bin/sh` runs commands and multi-stage pipelines
(`sort file | uniq | wc -l`), each stage a real forked process running a
genuine 1981 VAX binary.

**Interactive curses**: the genuine tape `/usr/games/rogue` runs end to
end — it digs a dungeon, draws the level with the real `termcap`/`curses`
screen model (via the mapped host termios), and responds to movement and
command keys.  Getting there turned up one genuine 1981 bug in the shared
`as/instrs` operand table: `mnegw` (0xae) lists its destination as
`ACCW+TYPL` instead of `ACCW+TYPW`.  That typo is harmless to `as`/`das`
(the operand type never changes assembled bytes or the disassembly — the
VAX derives an indexed operand's scale from the instruction at run time),
but a *simulator* uses it as the index stride, so `mnegw $1,base[rx]`
strode by 4 instead of 2 and walked off the end of rogue's curses word
array into `malloc`'s arena.  `as/instrs` is left byte-faithful to the
tape; apsim corrects the stride in its own private copy of the table
(see `initoptab`).

## Debugging aids

- `APSIM_DBG=N`   syscall/open logging at level 1
- `APSIM_WATCH=0xADDR`   report every byte write into `[ADDR,ADDR+4)` with the faulting PC
- `APSIM_DET=1`   make `time()`/`getpid()` return fixed values for reproducible runs
- On any fault/halt/unimplemented op, a **recent-PC ring** (last 16 PCs,
  oldest→newest) is dumped for post-mortem diagnosis.

## Known gaps (next iteration)

- **Signal delivery** works for both models.  The async terminal/kill/timer
  signals (HUP/INT/QUIT/TERM/ALRM/PIPE) are caught and delivered into a guest
  handler on the guest stack, with the interrupted context saved/restored on
  return.  4.1 `ssig` is one-shot (disposition reverts, 3rd handler arg is the
  pc); 4.2 `sigvec` is reliable — handler stays installed, the signal plus
  `sv_mask` are blocked while it runs, a real `struct sigcontext` is passed as
  `scp`, and `sigreturn(2)` (or a plain `ret`) restores it (honoring handler
  edits to `sc_pc`/`sc_sp`/`sc_mask`).  `SIG_DFL` terminates the guest.  A
  handler installed with `SV_ONSTACK` runs on the `sigstack(2)` signal stack.
- **CPU-fault routing**: emulated faults reach a guest handler if one is
  installed (else the fault is reported and apsim halts, so unimplemented
  opcodes stay visible).  `bpt` -> SIGTRAP; reserved/privileged/illegal
  instructions, user-mode `halt`, and unimplemented opcodes -> SIGILL;
  integer/packed divide-by-zero -> SIGFPE.  There is no SIGSEGV path: guest
  memory is a uniform sparse space that never faults (unmapped reads are 0,
  writes allocate).

- **Sockets** (opt-in via `APSIM_NET`): the 4.2BSD socket API is the direct
  ancestor of Linux's, so the full set passes through to host sockets --
  `socket`/`socketpair`/`bind`/`connect`/`listen`/`accept`/`send`/`recv`/
  `sendto`/`recvfrom`/`sendmsg`/`recvmsg`/`shutdown`/`getsockname`/`getpeername`/
  `get`+`setsockopt`.  `AF_INET` sockaddrs copy verbatim (network-order
  port/addr); `AF_UNIX` paths map under `APSIM_ROOT`.  `sendmsg`/`recvmsg`
  gather/scatter the iovec and carry access rights -- `msg_accrights` fd passing
  maps to host `SCM_RIGHTS`.  `set`/`getsockopt` translate the BSD `SOL_SOCKET`
  option numbers (which differ from Linux) to the host's.  Off by default
  (`AF_INET` is real host network access).  Verified: `socketpair` round-trip,
  guest->host over `127.0.0.1` and an `AF_UNIX` path, `sendmsg`/`recvmsg`
  including passing an open fd across a socketpair, and `SO_REUSEADDR`/`SO_TYPE`.

Syscall coverage.  vs V7/32V/3BSD (the 64-entry sysent, which base 4.1 and
4.1.snap also use unchanged): every user-mode call is implemented; the ~9 not
covered are privileged/kernel or obsolete (`mount`/`umount`, `stime`, `ptrace`,
`acct`, `sysphys`, `syslock`, `mpxchan`, `chroot`) and correctly fail for an
unprivileged guest.  vs the 4.1c set (145 real calls in `init_sysent`, the
transitional system that became 4.2): 110 covered.  Checked directly against
the user-callable `syscall.h`: **4.2 = 91/113, 4.3 = 92/114**.  In every case
the calls not covered are exactly three classes: privileged/kernel (`mount`,
`reboot`, `swapon`, `settimeofday`, `adjtime`, `quota`, `vhangup`, `revoke`,
`ptrace`…), the `mmap`/`munmap`/`mprotect`/`madvise` VM family, or dead-end
experiments (`sstk`, `getdopt`/`setdopt`, `vtrace`, `portal`, `mu_msg`…).  The
VM family is not a real gap -- `smmap()` is `#ifdef notdef` in **both 4.2 and
4.3**, so mmap did not work on either (and even the disabled code mapped only
character devices, not files); usable file mmap arrived with 4.3-Tahoe/4.4/
SunOS.  So apsim's `EINVAL` for it is faithful.  Note
`sbrk`(69) is unimplemented but harmless: 4.2/4.3 libc allocates via `break`(17),
which is.  (The `ptrace` gap means `adb` can't trace a child; `APSIM_ROOT`
substitutes for `chroot`.)  `sigreturn` is handled at both its 4.2 (139) and
4.3 (103) numbers.

**Kernel era (`APSIM_KERNEL`).**  Most era differences are already disambiguated
by syscall number (a 4.1 binary calls `stat`=18/`fstat`=28, a 4.2 binary calls
38/62, and they coexist), so a handful of reused numbers and the *directory
format* are the only genuine forks.  `APSIM_KERNEL` selects the era's defaults
(currently the directory format; the hook for future era-specific behavior).
The default is **auto**: at each image load apsim scans the text for a 4.2-only
syscall (`chmk $N` with N>=64, or the 4.2 `stat`/`lstat` numbers 38/40) and
picks 16-byte vs FFS directories accordingly -- verified to classify the real
4.1 and 4.2 `/bin/ls` correctly and to leave every 4.1 tape binary as <=4.1.
Note: v7/3bsd/4.1 share one ABI and are *not* distinguishable in a static
binary (there is no era stamp); the detectable split is <=4.1 vs >=4.2.
`APSIM_DIRFMT` still overrides the format explicitly.

`APSIM_KERNEL=sys3` selects the AT&T/USG **System III** personality instead of
the BSD lineage.  System III shares the V7 core but diverges at three numbers,
which apsim then routes to the USG meaning rather than BSD's: 57 `utssys`
(uname/ustat) not `symlink`, 62 `fcntl` not `fstat`, and 63 `ulimit` (BSD
leaves 63 unused).  Checked against the System III VAX `sysent` (47/58 real
calls covered; the rest are privileged `mount`/`ptrace`/`acct`/`chroot` etc.).
This must be explicit -- System III and BSD share the low syscall numbers, so a
static binary can't be told apart by the auto-detector.  (The System III VAX
port's kernel sources are here but its shipped userland is PDP-11, so this is
verified with vax11-as probes: `utssys` type 0 returns the `utsname`, `ulimit`
returns limits, `fcntl` passes through.)

`APSIM_KERNEL=svr2` selects the **System V Release 2** personality: the System
III core (so it routes `utssys`/`fcntl`/`ulimit` exactly as `sys3` does) *plus*
the SysV IPC cluster, which fills three slots left `nosys` in BSD -- `msgsys`
(49), `shmsys` (52), `semsys` (53) -- and `plock` (45).  Message queues and
semaphores pass through to the host's System V IPC (the flag/mode bits
`IPC_CREAT`/`EXCL`/`NOWAIT` and `IPC_RMID`/`SET`/`STAT` are identical to the
host's; only the sem-specific `semctl` commands are renumbered, and `long`/
`time_t` widen 4->8, so the `*id_ds` structs are translated field by field to
the guest's 32-bit VAX layout, clamping the 16-bit SVR2 counter fields).
Because a guest `fork()` is a real host `fork()`, a host IPC object created in
one guest process is shared by its children exactly as on the real kernel.
Verified with vax11-as probes against the genuine SVR2-VAX kernel sources (the
`msgsys`/`semsys`/`shmsys` sub-op dispatch and the `msqid_ds`/`semid_ds`/
`ipc_perm` layouts): a message-queue round trip (`msgget`->`msgsnd`->`msgctl`
IPC_STAT->`msgrcv`->IPC_RMID, contents and `msg_qnum`/`msg_qbytes` confirmed)
and a semaphore set (`semget`, `SETVAL`/`GETVAL`, `SETALL`/`GETALL`, `semop`,
IPC_RMID).  **Shared memory works for real**: `shmat` attaches the host SysV
segment and points the guest page-table entries for the attach range directly
INTO that mapping, so guest processes attached to the same id read and write
the same physical bytes -- and a host `fork()` inherits the attachment
shared, exactly as SVR2 `fork` does, while ordinary calloc'd guest memory
stays private.  `mem_reset` knows not to `free()` the foreign pointers and
detaches on exec.  `SHM_RND` honored; `SHM_RDONLY` attaches read-write
underneath (apsim has no per-page protection -- a host-RO page would turn a
guest store into a host SIGSEGV), so RO reads are correct but stores are not
trapped, the same class of fiction as `mprotect`.  Probed by
`tests/svr2shm.s`: the child attaches BY ID after fork, writes markers,
detaches, and exits before the parent attaches and verifies them -- a result
copy-on-write inheritance cannot produce.  `plock` needs privilege and faithfully
returns `EPERM` for the unprivileged guest.  Like `sys3`, `svr2` must be
explicit (SVR2 shares BSD's low numbers) and there are no VAX SVR2 userland
binaries to test against -- only the kernel sources -- so validation is by
probe.  SVR2 was the only VAX System V release; SVR3/SVR4 added `statfs`,
`uadmin`, etc. and are out of scope.

**NetBSD/vax ELF (in progress).**  NetBSD still ships a VAX port (10.0/10.1),
whose userland is statically-linked **ELF32** (`EM_VAX`) -- the *same* VAX
instruction set and the *same* `chmk`/carry syscall ABI as the a.out lineage
(`SYSTRAP(x)` is literally `chmk $SYS_x`, args in the `ap` frame, error in the
carry bit), so the CPU and the trap mechanism are already covered.  apsim
auto-detects an ELF image by its `\x7fELF` magic and loads it: each `PT_LOAD`
segment is mapped at its `p_vaddr` (bss past `p_filesz` reads back as zero,
since guest pages are `calloc`'d) and execution starts at `e_entry` (real code,
no a.out entry-mask skip); the a.out path is unchanged.  Loading an ELF selects
the NetBSD personality.  A synthetic `write`+`exit` binary (`tests/netbsd/`,
assembled by `vax11-as` and wrapped by `mkelf.py`) confirms the loader in
isolation; the real payoff is that **genuine, unmodified NetBSD 10.0/vax
binaries run**.

*Process start.*  NetBSD's crt0 `__start` enters with `r9` = `&ps_strings` and
`r7` = cleanup; `___start` reads `argc`/`argv`/`environ` from the `struct
ps_strings` and finds the ELF auxv right after `envp`.  apsim lays down the
SVR4-style stack (`argc, argv[], NULL, envp[], NULL, {AT_*,val}..., AT_NULL`),
writes a `struct ps_strings` at `PS_STRINGS` (`USRSTACK-16`), and sets `r9`.
The auxv carries `AT_PHDR`/`AT_PHENT`/`AT_PHNUM`/`AT_ENTRY`/`AT_PAGESZ`/
`AT_BASE`/`AT_{EU,RU,EG,RG}ID`.

*Startup syscalls* (all gated to the NetBSD personality, since the numbers
diverge from BSD above the shared low block): `mmap`(197) anonymous (bump
allocator; file-backed reads via `pread`) for the TLS block, `__sysctl`(202)
for `KERN_ARND` (stack-guard entropy) and `HW_PAGESIZE`, `_lwp_setprivate`/
`_lwp_getprivate`(316/317) for the TLS TCB, `_lwp_self`(311), `issetugid`(305),
`munmap`/`mprotect`/`madvise`/`minherit` (accepted), `break`(17, shared),
`__gettimeofday50`(418)/`__clock_gettime50`(427), and the modern 124-byte
`struct stat` via `__stat50`/`__fstat50`/`__lstat50`(439/440/441) -- 64-bit
`dev`/`ino`/`off`/`time`, packed at 4-byte alignment (VAX `BIGGEST_ALIGNMENT`).

*Working today* (the 6.8 MB statically-linked `/rescue` crunchgen binary, run as
each applet via `argv[0]`): `echo` (`echo hi`, `echo -n`, multi-arg), `test`/`[`
(`test 1 = 1`, `test -d /`, correct exit codes), and `cat` (reads real host
files through `__fstat50`+`read`/`write`).  Startup runs all the way through
libc init to `main`.

*Milestone 3 -- SOLVED (two hidden bugs + a syscall batch).*  The long-mysterious
"64-bit integer formatting is broken" symptom (`expr`/`ls`/`date`/`dd` garbage
or silence while `echo`/`cat`/`test` worked) turned out to be **no CPU bug at
all** but two emulation-environment bugs, found by *symbolizing the stripped
crunchgen binary against `libc.a`* (pin each object's link address by
relocation-aware byte matching; then every trace PC gets a `function+offset`
name and every `calls` a callee name from the relocations):

1. **`mmap` ignored NetBSD's `MAP_ALIGNED(n)`** (alignment request in the flag
   word's top byte).  jemalloc requires chunk-aligned chunks and computes every
   pointer->metadata lookup by *masking with the chunk alignment*; unaligned
   chunks made it read metadata from the wrong place (which reads as zeros in
   apsim's never-faulting memory), silently corrupting the heap on every
   free/realloc path.  Tools that never free (echo, cat, test) worked; tools
   that realloc (asprintf's exact-size realloc -- i.e. every number formatter)
   broke.  The symbolized trace showed `__ultoa(2)` producing "2" correctly and
   `asprintf` *succeeding* -- into a buffer whose arena had been double-booked.
2. **Syscall 13 collision: `time` [V7..4.3] vs `fchdir` [NetBSD]**.  fts(3)
   descends with `fchdir` and treats nonzero as failure; apsim answered with
   `time()`, so every fts consumer (`ls`, `pax`, ...) silently listed nothing.
   Found by disassembling `__fts_read60` from `fts.o` and matching its
   `calls fchdir` relocation against the trace.

Plus a batch of NetBSD syscalls: `__getdents30`(390, modern 64-bit-ino dirent
records built from host `getdents64`, with lseek pushback for partial reads),
`__wait450`(449), `__sigprocmask14`/`__sigsuspend14`(293/294),
`__sigaction_sigtramp`(340, handlers delivered via apsim's own frame),
`pipe2`(453), `poll`(209), `__vfork14`(282), `__getcwd`(296), `lseek`(199,
64-bit off_t in r0/r1), `__fstatvfs190`(485 -- **`opendir` gates on it** for
MNT_UNION/NFS detection), `__socket30`(394), `geteuid`(25), `getegid`(43,
gated: `times` for the old ABI), `setgid`/`setegid`/`seteuid`(181-183),
`get`/`setrlimit`(194/195, 64-bit rlim_t); and one CPU fix: **`rei` is legal in
user mode** (pops PC+PSL; NetBSD libc uses it in context-restore paths) -- it
had been misclassified as privileged.

**Working now** (all in `tests/netbsd/rescue.sh`, 31 checks): `sh` and `ksh`
with pipelines (fork+pipe+execve+wait), globs, and `$((...))` arithmetic;
`ls`/`ls -la`/`ls -l` (full fts + getdents; **owner/group names** resolved from
a real NetBSD `pwd.db` via `pread`+`pathconf` when a root is supplied, numeric
uid otherwise); `expr`; `date`; `dd`; `grep`; `ed`; `cat`; `echo`; `test`;
`hostname` (sysctl `KERN_HOSTNAME`, plus the `KERN_OSTYPE`/`OSRELEASE`/`VERSION`
and `HW_MACHINE`/`MODEL`/`MACHINE_ARCH`/`NCPU` uname family); `df`/`df -h`
(`__getvfsstat90`/`__statvfs190`/`__fstatvfs190` fill the modern 3268-byte
`struct statvfs` -- the `...90` suffix versions the *interface*, the pre-9.99
small struct lives at the `compat_90_*` numbers -- presented as a single ffs
root `/dev/ra0a` on `/`); a `gzip -c | gunzip -c` round-trip between two guests;
and a `pax -w | pax -r` archive round-trip (byte-exact, via `lchmod`/`lutimes`).

**Signals & job control.**  Forwarded signals are installed **without
`SA_RESTART`** so they interrupt a blocking guest syscall (glibc's `signal()`
default silently ate `^Z` on a guest blocked in `read()`); `sigsuspend`/
`sigpause` deliver the woken handler under the wait mask and restore the prior
mask only on its return (a bare `pause()` both raced and leaked the mask);
`SIGTTIN`/`SIGTTOU` are caught so the guest's disposition decides (a job-control
shell `SIG_IGN`s them).  With these, **`^Z` suspends a real blocking `cat` and
`SIGCONT` resumes it** (`tests/netbsd/catstop.c`, a forkpty harness), and
interactive `ksh` detects and reports a job stop (`[1] + Stopped  cat`).  Also
added: getpgrp(void)/getpgid/getsid/setsid, the NetBSD fcntl command numbers
(F_DUPFD_CLOEXEC=12, F_CLOSEM=10, F_MAXFD=11 -- ksh dups `/dev/tty` with
F_DUPFD_CLOEXEC), NetBSD `<->` host **termios** translation for
`TIOCGETA`/`TIOCSETA` (flag bits and `c_cc[]` indices both differ),
`__sigaltstack14`, `__getrusage50`, `__nanosleep50`, `rasctl` (no-op), and
`pathconf`/`fpathconf`/`lpathconf`.  A new `APSIM_TRACEDIR` writes one `-s`/`-t`
trace file per process (`trace.<pid>`) instead of interleaving a forked tree.

**The full interactive loop** -- `cat`, `^Z`, `jobs`, `fg`, resumed I/O, `^D`,
prompt -- **works in `ksh`**.  Closing it took three more kernel behaviours:

- *Guest `SIG_IGN` of the tty stop signals is mirrored to the host*
  (`sync_sigign`).  The host kernel consults its own disposition table when a
  background process touches the tty, and for an **orphaned** process group
  (any shell under a pty driver whose parent sits in another session) it turns
  "would stop" into an error -- so `ksh`'s `fg` reclaim, `tcsetpgrp` from the
  background with SIGTTOU ignored, failed ENOTTY until the guest's ignore was
  visible to the host.  (Exec now also resets caught-handler dispositions to
  SIG_DFL, per real exec semantics.)
- *Kernel **ERESTART** semantics.*  A blocking syscall that comes back EINTR
  only shows the error to the guest if a handler installed with interrupt
  semantics is about to run.  Otherwise -- handler with `SA_RESTART` (the 4.2
  `sigvec` default; old `signal()` keeps v7 interrupt semantics), a
  job-control stop, an ignored signal -- the PC is backed up to the `chmk` and
  the call re-issues invisibly.  `select`/`poll`/`pause`/`sigsuspend` are
  never restarted once a handler runs, per historical BSD.  Without this, a
  `fg`-resumed `cat` died with "Interrupted system call" instead of continuing
  its read ( `catstop.c` now asserts exit 0 to pin the behaviour).
  `SA_RESETHAND`/`SA_NODEFER` are honored too.
- *The **native NetBSD signal frame*** (`sendsig_sighelper` +
  `setupstack_siginfo3`).  A vers-3 trampoline registered via
  `__sigaction_sigtramp` switches delivery to the real ABI: siginfo_t +
  ucontext_t + a callg arglist `{3, sig, &si, &uc}` built on the guest stack,
  entry into libc's `__sigtramp_siginfo_3` with `fp` = handler, and return via
  a real `setcontext`(308) (`getcontext`(307) implemented as well).  All
  delivery state lives in guest memory, so a handler that **longjmps out**
  simply abandons its frame -- interactive `sh`'s `^C` handler does exactly
  that, and used to die after 16 of them when each delivery leaked a host-side
  nesting slot (`tests/netbsd/intrjmp.c` regression-guards 20 of them).
  a.out personalities keep the classic 4.2-style frame.

**Complete signal numbering and real networking.**  The guest<->host signal
maps now cover the whole NetBSD 1-31 range: SIGXCPU/XFSZ/VTALRM/PROF/USR1/USR2
translate to their (differently numbered) Linux twins -- guest `kill -USR1`
between guest processes crosses the host as Linux SIGUSR1(10), where the raw
number 30 would have been Linux SIGPWR -- and SIGINFO (`^T`), which has no
Linux equivalent, is bridged through the otherwise-unused SIGSTKFLT so it
round-trips too.  `__setitimer50`/`__getitimer50`(425/426) provide NetBSD's
`alarm(3)` and interval timers.  Host errnos are translated to BSD numbering
at the single syscall-return point (`errno_h2g`): the first 34 are shared v7
inheritance, but above that Linux and BSD diverge completely -- EAGAIN and
EDEADLK are literally swapped, and the whole socket range (Linux 88-115) sits
at BSD 36-61, so NetBSD's perror decoded Linux ECONNREFUSED(111) as "Previous
owner died".  Guest sockaddrs are read/written in the 4.3-Reno `{sa_len,
sa_family}` form under NetBSD (the 4.2 `{u16 family}` form otherwise).  With
those four, **the NetBSD `ftp` binary fetches a file over loopback HTTP**
under opt-in `APSIM_NET` (it arms `__setitimer50` twenty times per transfer),
and `kill -USR1`/`-INFO` traps fire across guest processes.

**The applet sweep and the movc3 overlap bug.**  Systematically running the
previously-untested /rescue applets brought the everyday tools up --
`cp`/`mv`/`rm`/`ln`/`mkdir`/`rmdir`/`pwd`/`chmod`, `tar` (byte-exact
round-trip), `sleep`, `kill`, `ed`/`ex`/`more`/`less`, `stty -a` (full flag
decode on a real pty), **full-screen `vi`** (insert + `:wq` through a pty),
and **`tetris`** (curses + raw mode + `setitimer` fall timer) -- via a batch
of new syscalls: the `*at` family (`linkat` 457, `renameat`, `mkdirat`,
`faccessat`, `fchmodat`, `fchownat`, `fstatat`, `utimensat`, `openat`,
`readlinkat`, `symlinkat`, `unlinkat` -- NetBSD 10 coreutils reach for these,
and the AT_* flag bits differ from Linux's), `clock_nanosleep`(477, what
`sleep(1)` uses now), and `__select50`(417, vi's input engine).  `vi` also
needs assets: base.tgz's `/usr/share/misc/terminfo.cdb` in the guest root and
a `/var/tmp/vi.recover` directory.

The sweep's big catch was **a CPU bug**: `bzip2 -d` produced corrupt output
("abc" round-tripped as "aac") while compression was byte-perfect.  The hunt
-- an `APSIM_BFDBG` log proving every bit-field extract and every bsBuff
refill correct against the file's actual bits, then a python reference
decoder pinning the divergence to the move-to-front stage, then an
instruction-trace diff of the correct vs corrupt symbol -- ended in libc's
`memmove`, which on NetBSD/vax is nothing but a chunked **`movc3`**: the VAX
spec guarantees the block-move instructions handle overlapping strings (as
if the source were fully fetched first), and apsim's naive forward loop
propagated the first byte whenever dst > src.  Every MTF shuffle that moved
a symbol up by >= 2 corrupted.  Fixed with a backward copy on forward
overlap (movc5's moved portion too); `tests/netbsd/movc3o.s` pins the
semantics and `rescue.sh` round-trips bzip2.

**Dynamic ELF -- the whole base system runs.**  `PT_INTERP` support: the
loader maps the main executable, then maps `ld.elf_so` (ET_DYN, at
0x70000000) and starts *there* with `AT_BASE` set; rtld relocates itself,
mmaps the `DT_NEEDED` shared libraries, and jumps to the program's entry
from `AT_ENTRY`.  Three things had to be true for that to work:

- *Start at `e_entry + 2`* -- NetBSD/vax `setregs` skips the entry symbol's
  2-byte register-save mask.  Static crt0 pads the slot with `nop;nop`
  (which is why entering at +0 had worked), but `_rtld_start` has a real
  `.word 0` there: two 0x00 opcodes, i.e. `halt`.
- *mmap correctness*: `MAP_FIXED` must still load the file (rtld places
  every library's data segment with `MAP_FIXED` inside a reserved range;
  "honor the address, load nothing" handed it zeros), and `MAP_ANON` must
  zero-fill explicitly (fresh pages are calloc'd, but rtld overlays bss on
  the tail of a file mapping, where stale file bytes lurk).
- *Absolute symlinks re-rooted*: a real distribution tree is full of links
  like `/usr/libexec/ld.elf_so -> /libexec/ld.elf_so`, whose targets must
  resolve under `APSIM_ROOT` (as chroot would), not on the host.
  `hostpath` now iteratively rewrites absolute link targets -- except for
  the l-family/link-manipulating syscalls (`lstat`, `readlink`, `unlink`,
  `rename`, ...), which operate on the link itself (a re-rooted guest
  `unlink` of a symlink would have deleted its *target*), and `/dev/*`,
  which stays host-side (`/dev/stdin` is itself an absolute symlink).

With base.tgz extracted as the guest root, the dynamically-linked userland
just works: `sh`/`ksh`/`csh`, `awk`, `sed`, `sort`, `wc`, `bc`, `dc`, `m4`,
`tr`, `cut`, `diff`, `find`, `du`, `env`, `grep`, `cksum`, `date`, `id`
(name resolution via the shared nsswitch/db stack), `uname`, and
full-screen dynamic `nvi` with shared libcurses -- plus interactive dynamic
`ksh` with the complete job-control loop (`^Z`/`jobs`/`fg`).  rtld runs the
same syscall surface the static world already used (open/mmap/munmap/
mprotect/`__fstat50`/`issetugid`/`_lwp_setprivate`).

**`ps` works.**  With the real-fork model, the guest's process table IS the
set of live host processes running this same apsim binary -- so
`KERN_PROC2`, `KERN_LWP` and `KERN_PROC_ARGS` are synthesized by
enumerating host `/proc`, keeping entries whose `/proc/N/exe` matches our
own, and translating each `stat` line into a NetBSD `struct kinfo_proc2`
(680 bytes; the layout is alignment-invariant, so hardcoded offsets are
safe on any host).  The guest program *name* survives in-process guest
exec because `load_image` publishes it with `prctl(PR_SET_NAME)`, where
the scan reads it back from `/proc/N/comm`.  One subtlety:
`kvm_getproc2`'s sizing call passes count=0 with a null buffer -- the
count caps the copy-out only, and clamping the sizing result to it made
`ps` show exactly one process.  In an interactive dynamic shell, `ps`
now shows the shell, background jobs and itself, with tty names resolved
(the `/dev` passthrough lets devname scan real host ptys), states, and
the `+` foreground flag.  `KERN_BOOTTIME` comes from `/proc/uptime`.

**kqueue/kevent -- `tail -f` follows live.**  A kqueue is a placeholder
host fd (so guest fd numbering and close() behave) with the registered
filters in a side table; `kevent` applies the changelist and then polls:
`EVFILT_READ`/`WRITE` via host `poll()`, `EVFILT_VNODE` by watching
`fstat` deltas (size growth = `NOTE_EXTEND|WRITE`, vanished link =
`NOTE_DELETE`), `EVFILT_TIMER` by interval, on a 100ms tick.  `kqueue`,
`kqueue1`, `__kevent50` and `__kevent100` all serve the 28-byte VAX
`struct kevent`.  Chasing a 1-in-20 flake in the cross-process trap test
also uncovered a real delivery bug: `deliver_signals` cleared `SigRaised`
and delivered only the FIRST pending signal, orphaning any second signal
that had arrived together with it (a subshell's SIGCHLD racing a `kill`)
until some later signal re-raised the flag -- possibly never.  The gate
now stays hot while anything is pending.

**siginfo bodies carry real data.**  The host catchers are installed with
`SA_SIGINFO`, so the host's own siginfo feeds the guest's: a native-frame
handler's `siginfo_t` now carries `si_code`, and per class -- SIGCHLD gets
`_child` (`si_pid`, `si_uid`, `si_status`, with a KILLED/STOPPED status
crossing back to guest signal numbering, plus `si_utime`/`si_stime` forwarded
straight from the host's own SIGCHLD siginfo), kill-style signals get `_rt`
(sender `si_pid`/`si_uid`; timer expiries present as `SI_TIMER`), and the
emulated CPU faults get `_fault` (`si_addr`, generic subcode) -- one slot
per signal, one-shot, like the kernel's non-queued delivery.  The classic
4.2 frame's `code` argument now carries the fault subcode too.  Probed by
`tests/netbsd/chldinfo.s`: a hand-written vers-3 trampoline + handler
asserts a forked child's exit reports `CLD_EXITED` with the right pid and
status 42 in the siginfo body.

**ptrace -- the cooperative debug channel (phase 1, opt-in `APSIM_PTRACE`).**
The obstacle is that a debugger wants another process's private state -- its
guest registers are the `R[]` array in a different apsim, its memory is that
process's calloc'd pages, and single-step means "run one *guest* instruction,"
which no host facility gives.  So a traced process ("tracee") **never
host-stops**: on a trace event it parks inside apsim serving a control socket
-- exactly as a real kernel keeps a traced-stopped process inspectable, and
the shape gdbserver uses for the same reason.  The tracer (its parent, an
apsim too) discovers tracees when they connect to its abstract listening
socket `@apsim.pt.<pid>`, and its `wait()` reports their stops as a synthetic
`WIFSTOPPED` with no host stop occurring.  Because the tracee serves its
**own** registers and memory, `PT_READ`/`WRITE`/`GETREGS`/`SETREGS` are
`r32`/`w32` on itself and single-step is a one-iteration flag -- the parts
hard in a real kernel (cross-address-space access, hardware single-step) are
trivial in an interpreter, and the part trivial in a kernel (servicing a
stopped process) is what the channel provides.  A trace-stop routes every
signal but `SIGKILL` (caught, ignored, or default) through the park loop;
`execve` of a traced image stops with `SIGTRAP` before the first instruction;
a planted `bpt` (or any CPU fault under a debugger) becomes a trace event.
`PT_TRACE_ME`/`READ_I`/`READ_D`/`WRITE_I`/`WRITE_D`/`CONTINUE`(with signal
injection)/`STEP`/`KILL`/`DETACH`/`GETREGS`/`SETREGS` are implemented; the
17-int VAX `struct reg` maps directly to `R[0..15]`+`pack_ps()`.  Internal
channel fds are moved to >=300 and skipped by `F_CLOSEM`.  The whole feature
is gated behind `APSIM_PTRACE`, so with it unset every wait path and signal
path is byte-for-byte unchanged.  Probed by `tests/ptrace.s`: one binary
forks and debugs itself end to end -- catch the trace-stop, read `r6` and a
memory word across the process boundary, plant a word and set `r7` in the
child, single-step twice asserting the pc advances exactly one byte, continue,
and reap the clean exit.

Phase 2 added `PT_IO` -- the bulk-memory path a real debugger uses instead of
word-at-a-time `PT_READ_D`: a `struct ptrace_io_desc {op, offs, addr, len}`
streams `len` bytes across the channel in one round trip, either direction.
`tests/ptrace.s` exercises it (bulk read of a word matching `PT_READ_D`, bulk
write of a value the child then verifies).

**Trying to drive a real `gdb`, and the single-LWP wall.**  The NetBSD comp
set ships a full VAX `gdb`; running it flushed out the whole libpthread
startup surface, since `gdb` links `libpthread` and `libstdc++`.  Implemented
to get there: the single-LWP primitives `___lwp_park60`/`_lwp_unpark`/
`_lwp_unpark_all` (a process with one thread never waits on another LWP, so
the no-timeout park returns 0 and a timed park sleeps then `ETIMEDOUT`),
`_lwp_ctl` (hands back a small `lwpctl` fast-info area), `_lwp_kill`/
`_lwp_setname`/`_lwp_detach`/`_lwp_getname`, a **resource-aware `getrlimit`**
(`RLIMIT_STACK` must be a sane finite size or libpthread's main-stack sizing
rejects it), `HW_NCPUONLINE`=1 (so `hardware_concurrency()` is 1 and thread
pools don't fan out), and `__posix_fadvise50`.  With those, `gdb` runs
**~12,900 syscalls** of clean emulation -- full dynamic load, libpthread and
libstdc++ init, self-setup -- before its one `_lwp_create`.  That is the
wall: apsim has a single `R[]` register context per process, so it cannot
create a second LWP; `_lwp_create` returns `EAGAIN` (a *catchable* thread
error, so a pool that degrades gracefully falls back to synchronous), but
`gdb`'s startup thread is not optional and its `std::thread` throws
uncaught.  Real multi-threaded guests need genuine LWPs -- first solved with a
cooperative green-thread scheme (one `R[]` swapped between instructions), then
replaced by the host-thread-per-LWP + GIL model described next, which is what
runs today.

The LWP surface is not wasted on `gdb`: it lets **every other libpthread-linked
dynamic binary** initialize and run.  `xz` -- which links `libpthread` and,
unlike `gdb`, tolerates the `_lwp_create` `EAGAIN` by running single-threaded
-- now round-trips a file between two guests (in `rescue.sh`).

**Host-thread-per-LWP + a GIL (the current model).**  Each guest LWP is a real
host `pthread`; a single global interpreter lock (the GIL) lets exactly one
thread interpret guest code at a time, and a thread drops it only while parked
or blocked in a host syscall on the guest's behalf.  All LWPs share the ONE
guest page table, so **threads share memory for free** -- the part that's
murderous in a real kernel and a no-op here (the same theme as `shmat` and
`ps`).  The per-LWP execution context (`R[]`, CC bits, the signal-delivery
state) lives in `__thread` storage, so nothing is swapped through a save area;
the context *is* the host thread's TLS.  This replaced an earlier cooperative
green-thread scheme (one `R[]` swapped between instructions) whose fatal gap was
that a blocking host syscall on one LWP froze all the others -- impossible here,
because a thread blocked in the kernel isn't holding the GIL, so a sibling
acquires it and runs.

The GIL is a CPython-style mutex + condvar + generation-counter hand-off
(`gil_take`/`gil_drop`/`gil_yield`); the preemption point hands it to a waiting
sibling every ~20 000 instructions so CPU-bound threads share, and single-LWP
processes never contend (the drop is a no-op when `Nlwp==1`, so the entire
non-threaded corpus pays nothing).  `_lwp_create` spawns a detached host thread
that loads the start ucontext's gregs into its TLS (honoring `_UC_TLSBASE`),
takes the GIL, and interprets; `_lwp_park`/`_lwp_unpark`/`_lwp_wait` block on a
per-LWP condvar on the GIL mutex (with a 50 ms poll cap so an all-parked process
still wakes to deliver a signal); `_lwp_exit` ends its host thread via
`pthread_exit` (the last LWP `exit()`s the process).  Every blocking syscall
(`read`/`write`/`select`/`poll`/`wait*`, `connect`/`accept`/`recv*`,
`nanosleep`/`pause`/`sigsuspend`, `flock`, `msgrcv`/`msgsnd`, and apsim's own
`pt_wait`) drops the GIL around the raw host call.  `fork()` in a multithreaded
process resets the child to a single LWP with a fresh GIL (only the calling
thread survives), which is safe because at fork no sibling is inside apsim's own
state -- they are all in a kernel block or a condvar wait.

`APSIM_KERNEL=netbsd` forces the NetBSD ABI for an a.out so the probes exercise
it: `tests/lwp.s` (a worker writes shared memory, exits, main reaps -- proving
the shared address space), `tests/lwppark.s` (a five-round park/unpark
ping-pong), `tests/lwppipe.s` (one LWP blocks in a host `read` on an empty pipe
while the *only* thread that can fill it is the sibling -- the exact "one LWP
blocks while another runs" property, a hard deadlock in the old model), and
`tests/lwpstress.s` (the ping-pong at 200 000 rounds -- a single lost wakeup
deadlocks the pair, so passing proves the condvar rendezvous is race-free under
real concurrency, since `Gil_mtx` serializes the state check against the
unpark).  `APSIM_LWPDBG` traces the LWP/fork/ptrace lifecycle to stderr.

With real threads, **the actual multithreaded C++ `gdb` 11 from the comp set
runs** -- it creates its worker thread on a real host thread, completes startup,
and **drives the ptrace channel to debug a target end to end**: `run` forks the
child, catches the exec-stops, `PT_GET_SIGINFO`/`PT_GETREGS` read the stopped
state, resumes, and runs the program to exit (a debugged `echo` prints its
output under gdb's control).  Getting the debugger surface working took
`PT_GET_SIGINFO`, `PT_LWPNEXT`/`PT_LWPSTATUS`, `PT_GET_PROCESS_STATE`,
`PT_RESUME`/`PT_SUSPEND`, `PT_SETSTEP`/`PT_CLEARSTEP`, and one bug worth
recording: the first stop asserted in gdb's thread bookkeeping
(`switch_to_thread: thr != NULL`) because apsim reported the SIGTRAP's `si_code`
as `SI_USER`(0).  NetBSD's `nbsd-nat.c` does `if (code <= SI_USER) return`
*before* it re-tags the stopped thread's ptid from `(pid)` to `(pid, lwp)` -- so
a 0 code made gdb skip the re-tag and fail to find the thread.  Reporting the
real trap codes (`TRAP_EXEC`=3, `TRAP_BRKPT`=1, `TRAP_TRACE`=2) fixed it.
`trace_stop` also `SIGCHLD`s the tracer, as real ptrace does on every stop.

**gdb `starti`/`stepi` -- solved, and the bug was apsim's, not gdb's.**  gdb
commands that *stop* the target and return to the command loop (`starti`,
`stepi`) hung, while `run` worked.  The instrumented hunt went through two wrong
theories (a cooperative-scheduling deadlock; then "gdb-internal async event
plumbing") before the diagnostic that settled it: **a guest backtrace through
the VAX frame chain** (fp -> saved pc@+16, saved fp@+12, walked at the blocking
`read` and symbolized against `nm` of the unstripped gdb binary):

    serial_event_clear <- blocking read(fd=5, 1)
    invoke_async_signal_handlers
    gdb_do_one_event
    wait_sync_command_done
    execute_command

gdb's event loop *drains* its serial-event pipe with 1-byte reads, relying on
the pipe being `O_NONBLOCK` -- which ser-event.c sets with `fcntl(F_SETFL)` at
creation.  apsim passed F_SETFL/F_GETFL flag words **raw** between guest and
host, and NetBSD `O_NONBLOCK` is `0x4` while Linux's is `0x800` -- so the
guest's `O_NONBLOCK` silently did nothing, the "non-blocking" pipe stayed
blocking, and the first drain of an empty pipe hung the event loop forever.
(4.2BSD `FNDELAY`=04 has the same value, so the historical personalities were
equally affected.)  The fix is `fl_g2h`/`fl_h2g` translation of
NONBLOCK/APPEND/ASYNC on both fcntl paths.  With it, **the full debugger loop
works**: `starti` stops at the rtld entry, `x/4i $pc` disassembles real VAX
instructions read over the ptrace channel, each `stepi` advances the PC by
exactly the disassembled instruction's length (2/3/7/8 bytes...), `info
registers` reads back live state, and `continue` runs the inferior to a clean
`[Inferior 1 exited normally]`.  The opt-in `NBGDB=<full-root>` check in
`rescue.sh` regressions the whole loop.  (The startup "OS ABI NetBSD not built
in" warning -- the vax signal-frame/solib *osabi* tdep -- remains cosmetic.)
The `APSIM_LWPDBG` small-read backtrace that cracked this is kept as a
permanent diagnostic.

**Per-LWP signal routing.**  Signals are per-thread as POSIX requires.  Masks
were already per-LWP (`Gsigmask` is `__thread`); now dispatch is too.  Each glwp
carries a thread-directed `tpending[]` set; `deliver_signals` delivers a thread-
directed signal to *its* LWP first, then a process-directed one to any LWP whose
mask leaves it unblocked (so a process signal blocked in the running thread is
picked up by a sibling, not dropped).  `_lwp_kill(lwp, sig)` sets the target's
`tpending` and *rouses* it (`lwp_poke`): a condvar wake if it is parked, or a
host `pthread_kill(WAKESIG)` -- a no-op-handler signal whose only job is to
`EINTR` a target blocked in a host syscall -- so the guest signal reaches it
promptly instead of only when the syscall returns.  Two probes pin it down:
`tests/lwpkill.s` (a `_lwp_kill` aimed at a thread that *blocks* the signal
stays pending there and is **not** delivered by a sibling that leaves it
unblocked -- it terminates the process under the old process-wide model, and is
`ok` with routing) and `tests/lwpwake.s` (`_lwp_kill(SIGKILL)` interrupts a
worker blocked in a `read`, killing the process in ~0.3 s rather than hanging).

A debugging postscript: before the real causes surfaced, the symptom was
methodically mis-attributed to the CPU, and each suspect was cleared by an
isolation probe now kept as a regression in `tests/netbsd/` -- `casetest.s`
(the `case`/`casel` jump table), `va64.s` (64-bit `calls`-frame varargs),
`mq.s` (`movq` in every addressing mode), `vafwd.s` (va-list forwarding with a
64-bit `va_arg`).  All passed, correctly indicating the fault was environmental
rather than a CPU primitive.  The technique that finally cracked it -- pinning
each `libc.a` object's link address inside the stripped crunchgen binary by
relocation-aware byte matching, then symbolizing the instruction trace and
resolving `calls` targets from relocations -- turns any stripped-binary hunt
into a symbolic one, and the `-t` trace now dumps all of r0-r11 to support it.

**Job control, verified end-to-end** (`tests/`).  A small C harness (`jc.c`,
using `forkpty`) puts apsim under a real controlling pty -- the exact setting a
login shell has -- and drives the primitives that can't be exercised any other
way, each with a `vax11-as` probe.  `tests/run.sh` runs three:

- `jcpgrp` -- `TIOCGPGRP`/`TIOCSPGRP` foreground-group get/set round-trips
  through the real tty.
- `jcstop` -- a `^Z` written to the pty master reaches the line discipline as
  `VSUSP`, which sends `SIGTSTP` to the foreground group; the guest stops (host
  `SIGSTOP`), and a subsequent `SIGCONT` resumes it and delivers the guest's
  `SIGCONT` handler.
- `jcshell` -- the full two-process dance: a guest "shell" forks a job,
  `setpgid`s it into its own process group, hands it the terminal with
  `tcsetpgrp`, then `^Z` suspends the job, the shell's `wait3(WUNTRACED)` reaps
  the stop (status `0177`), and `SIGCONT` (fg) runs it to completion -- which
  the shell reaps with a plain `wait`.

One fidelity note: because a guest stop is realized as a host `SIGSTOP`
(`kill(getpid, SIGSTOP)`), a `wait`-ing guest parent always sees stop signal
`17` (STOP), even when the trigger was `TSTP`/`TTIN`/`TTOU` -- the originating
guest signal can't cross the real-`fork` boundary in the wait status.  Programs
that only test *that* a child stopped (the common case) are unaffected.

The *genuine* `csh` binary runs interactively through a pty (`rescue.sh`)
with **full foreground job control**: the REPL prompt, variable expansion,
`^Z` suspends the running job (`Suspended`), `jobs` lists it, and `fg`
resumes it.  Getting `^Z` to work fixed a real livelock: csh *blocks*
SIGTTOU around its `tcsetpgrp`, but `sync_sigign` only mirrored an *ignored*
tty stop signal to the host, not a *blocked* one -- so the host kept raising
SIGTTOU on the tty ioctl (EINTR -> ERESTART -> re-issue, millions of times)
while the guest, having blocked it, could never deliver it.  Per POSIX a
background process with SIGTTOU blocked *or* ignored has `tcsetpgrp` complete
with no signal, so `sync_sigign` now mirrors the block too, and it re-runs
after every `sigprocmask`/`sigblock`.  Socket options
beyond `SOL_SOCKET`/TCP/IP are best-effort; `SO_ERROR` returns the host errno
value.

## Provenance / license

The 4.1BSD-derived runtime content this simulates falls under the Caldera
ancient-Unix license.
