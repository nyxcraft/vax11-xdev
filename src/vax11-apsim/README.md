# apsim — a user-mode VAX simulator for genuine 4.1BSD binaries

`apsim` runs classic 4.1BSD VAX `a.out` binaries (0407/0410/0413) directly on
a modern LP64 Linux host, in the spirit of `~/pdp11-bsd28-apsim` and of
user-mode personalities like `qemu-user`: VAX user-mode instructions are
emulated, 4.1BSD `chmk` syscalls become host syscalls, and guest paths
resolve inside a bundled root directory.

Built as part of the [vax11-bsd41 cross-toolchain](../README) alongside
`das`: like `das`, its operand decoder is driven by the assembler's own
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

**Syscalls**: files (open/close/read/write/creat/lseek/unlink/link/access/
chmod/stat/fstat/dup/dup2/chdir/umask), **process creation via real host
fork — fork/execve/wait/pipe**, ids, time, `sbrk`, **4.1BSD one-shot signal
delivery** (`ssig`/`kill`/`pause`/`alarm` — handlers run on the guest stack
via the CPU call convention and resume the interrupted context), and the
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

- **Signal delivery** now works for the 4.1BSD one-shot model: the async
  terminal/kill/timer signals (HUP/INT/QUIT/TERM/ALRM/PIPE) are caught and
  delivered into a guest handler on the guest stack, with the interrupted
  context saved/restored on return; `SIG_DFL` terminates the guest and the
  disposition resets one-shot after each catch.  Still to do: the 4.2BSD
  reliable-signal frame (`sigvec` masks + a real `sigreturn`/`sigcontext`,
  so the `scp` handler argument is currently 0), CPU-fault → guest-signal
  routing (SIGILL/SIGSEGV/SIGFPE to a guest handler), and job control.

## Provenance / license

The 4.1BSD-derived runtime content this simulates falls under the Caldera
ancient-Unix license.
