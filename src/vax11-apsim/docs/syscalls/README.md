# Syscall numbers, per universe

apsim stands in for a kernel at the `chmk` boundary, so a number like 164 has no
meaning until you say *whose* 164. This directory is the ground truth for that
question: `numbers.tsv` holds every VAX syscall number and name for every
universe apsim implements, extracted from each system's own authoritative
file, with `MANIFEST.tsv` recording exactly which file and its checksum.

It exists because guessing here is silent. A wrong number does not fail to
compile or crash; it answers the wrong question convincingly, and the program
carries on. Two defects found while adding the Ultrix universe were of
exactly that shape, and both would have been visible at a glance in the table
below.

## Regenerating

    python3 collect.py

Reads the sources listed in `MANIFEST.tsv` and rewrites `numbers.tsv`. The
vendor trees are **not** committed — the same convention the NetBSD rescue sets
follow (`tests/netbsd/fetch-sets.sh`): the repository keeps the derived facts
and the provenance, not the distributions. `collect.py` prints `MISSING` for any
source it cannot find and carries on with the rest.

What that convention costs is the ability to get the trees back, so
[`extract/`](extract/) holds the tools that produce them from a downloaded
tape or disk image — a SIMH `.tap` reader, a 4.2BSD `dump(8)` reader, and a
read-only FFS reader. None of the three has an equivalent on a modern host.

`sweep.py` is the other half: it runs every command binary in a extracted tree
and counts the ones that hit an unimplemented call, which is where the coverage
figures in the apsim README come from.

    python3 sweep.py <tree> ultrix 3.0
    python3 sweep.py <tree> ultrix 4.2 bin,usr/bin,usr/new,usr/games

The fourth argument overrides where it looks. The base releases keep commands
in `bin`, `usr/bin`, `usr/ucb` and `etc`; the Unsupported tapes scatter them
through `usr/new`, `usr/games`, `usr/bin/X11` and `usr/lib/lisp`, and a binary
the sweep never looks at is not evidence of anything.

It reports what it had to *skip* as well as what it ran. That is not decoration:
the uucp set ships mode `0111`, execute-only, and an earlier version skipped
those silently — understating the denominator by ten binaries on Ultrix 1.0. A
binary the sweep cannot read is untested, not passing. It also carries a
blocklist, because apsim gives the guest the real filesystem and a few hundred
vintage binaries include `rm`, `dd` and `newfs`.

## Where each one comes from

| universe | authoritative file | obtained from |
|---|---|---|
| 3BSD | `usr/include/sys.s` | TUHS |
| 4.1BSD | `usr/include/sys.s` | TUHS |
| System III | `usr/src/uts/vax/os/sysent.c` | TUHS — note this is the **VAX** table, not the PDP-11 one beside it |
| 4.2BSD | `usr/include/syscall.h` | CSRG |
| 4.3BSD | `usr/include/syscall.h` | CSRG |
| 4.3BSD-Tahoe | `usr/include/syscall.h` | CSRG |
| 4.3BSD-Reno | `usr/src/sys/sys/syscall.h` | CSRG |
| BSD Net/2 | `usr/src/sys/sys/syscall.h` | CSRG |
| 4.4BSD | `usr/include/sys/syscall.h` | CSRG |
| 4.4BSD-Lite1, Lite2 | `usr/src/sys/sys/syscall.h` | CSRG |
| 4.3BSD-Quasijarus | `sys/h/syscall.h` | the VAX-only 4.3 continuation |
| Ultrix-32 1.0 | `usr/include/syscall.h` | bitsavers `ultrix/1.0`, `ultrix-32-V1-Bin-16MT-1of2`, tape file 4 (a tar of `/usr`) |
| Ultrix-32 1.1 | `usr/include/syscall.h` | bitsavers `ultrix/1.1`, `BB-FP05A-BE_ULT32_1.1_UPD85`; cross-checked against `ultrix-32_1.1_sys_sw_1of2` |
| Ultrix-32M 1.2 | `usr/include/syscall.h` | bitsavers `ultrix/1.2`, the 38 RX50 floppy images — see [`extract/`](extract/) |
| Ultrix-32 2.0 | `usr/include/syscall.h` | bitsavers `ultrix/2.0`, the SUPPORTED tape (`AQ-JU85B-BE`) — file 2 is a `dump(8)` root, files 3–20 are tar subsets, and **all** of them are needed |
| Ultrix-32 2.2 | `usr/include/syscall.h` | bitsavers `ultrix/2.2`, the Supported tape (`BB-JU92C-BE`) — same shape as 2.0's |
| Ultrix-32 3.0 | `usr/include/syscall.h` | bitsavers `ultrix/3.0`, `Ultrix-32_3.0_supp.tap.gz`, subset `ULTBASE030` |
| ULTRIX 4.0 | `usr/sys/h/syscall.h` | bitsavers `ultrix/4.0`, `Ultrix_4.0_Supported`; `/usr/include/syscall.h` is a symlink here too |
| Ultrix-32 4.5 | `usr/sys/h/syscall.h` | `Ultrix_VAX_4.5.img` (fsck.technology), setld subsets `ULTBASE450`/`ULTBIN450`; `/usr/include/syscall.h` there is a dangling symlink |
| UNIX/32V | libc `.set` stubs | TUHS — the pre-4.1 VAX numbering (50 numbers) |
| NetBSD/vax a.out (1.2) | `sys/kern/syscalls.master` | github NetBSD/src tag `netbsd-1-5` (keyed `netbsdaout`; stat ABI pinned to 1.2) |
| NetBSD/vax 1.6-5.x | `sys/kern/syscalls.master` | github NetBSD/src tag `netbsd-5` (keyed `netbsd15elf`) |
| NetBSD/vax 6-10 | `usr/include/sys/syscall.h` / `syscalls.master` | the rescue sets (`tests/netbsd/fetch-sets.sh`) / tag `netbsd-10` (keyed `netbsd`) |
| OpenBSD/vax 2.7-5.8 | `sys/kern/syscalls.master` | mirror.planetunix.net `OpenBSD-archive` (the 5.8 named table; keyed `openbsd`) |

Four formats, because the answer moved as UNIX did — `collect.py` reads all
four:

- **`sysent`** — a kernel table with `/* N = name */` comments (System III)
- **`set`** — libc's assembler stubs, `.set name,N` (3BSD, 4.1BSD)
- **`equ`** — the same idea in PDP-11 notation, `name = N.`
- **`define`** — an actual `<syscall.h>`, `#define SYS_name N` (4.2BSD onward)

Before 4.2BSD there is no `syscall.h` at all. Asking for "the header" for 3BSD
or System III has no answer; the numbers live in libc's stubs and the kernel's
dispatch table, and those are what is read here.

Not every tape is worth extracting. The **SA** tapes (`AQ-JU00B-BE` for 2.0,
`AQ-JU00C-BE` for 2.2) are the standalone bootstrap — `Ultrixload` plus a
generic kernel, around 1 MB, with no userland on them at all and not one tar
member. Their only use here is as a second witness to the release: each
carries a kernel built the same day as the one on its supported tape
(`Ultrix V2.0-1 System #4`; `Ultrix V2.2 System #2`).

The **Supported** tape is the one that matters, and it needs taking whole:
file 2 is a `dump(8)` root filesystem and everything after it is tar subsets —
twenty of them for 2.2. Extracting only the tars costs about a third of the
userland.

Every distribution tape here has the same two-part shape and both parts are
needed: **a `dump(8)` root filesystem** in an early file, then the subsets
(tar on 2.0/2.2, `compress`ed tar on 3.0). Taking only the subsets is the
mistake that cost 2.0 a third of its userland, and on 3.0 it silently omitted
`/bin/sh`, `/bin/init` and `/etc/passwd` — the root filesystem holds what no
installable subset does. Check the early files for `01 00 00 00` at offset 0,
which is `dump`'s `TS_TAPE`, before assuming a tape is all tar.

**4.2 is not in this table either, for the same reason.** `ultrix/4.2` has
only `Ultrix_4.2_Unsupported` — no Supported tape, and the Unsupported one is
optional software rather than an OS: thirty `ULX*` subsets holding APL, Franz
LISP, Icon, Modula-2, f77, INGRES, RCS, news, the games and the X11 clients.
No `dump(8)` root, no `/usr/include`, so no `syscall.h`. It is a good *corpus*
even so, and an unusual one — 253 command binaries that exercise interpreters
and floating point rather than the base utilities — but it cannot say what 4.2
numbered anything.

**2.3 is not in this table, and cannot be.** The only thing under
`ultrix/2.3` is `BB-LV81A-BE_Ultrix-32_2.3_UWS_1.2_88` — an update kit
bundled with Worksystem Software, about 1 MB: 55 files, mostly patched kernel
objects (`nfs_server.o`, `ufs_syscalls.o`, drivers) plus a dozen replacement
admin binaries. There is no `/usr/include` on it, so no `syscall.h`, and no
`init_sysent.o` either, so the numbering cannot be recovered from the objects.
Of its command binaries all but three are `fsck`/`mkfs`-class tools the sweep
declines to run. Nothing it does contain needs a call apsim lacks. No base
2.3 distribution is on bitsavers.

## What Ultrix asks for and apsim does not answer

    python3 gaps.py

Of the 31 numbers DEC added on top of BSD, apsim answers 8. The interesting
part is not the count but the split, which `gaps.py` prints: **12 of the 23
unanswered are already implemented**, reachable only from another
universe's number. System V IPC is the clearest — apsim translates it to
the host's, but only through SVR2's multiplexed `msgsys`/`semsys`/`shmsys` at
49/53/52, so an Ultrix guest asking for `msgget` at 152 gets `ENOSYS` from
machinery sitting right there. `setsid`, `sigpending`, `plock` and `ustat` are
the same story at 172, 171, 160 and 162.

That is this project's recurring trap seen from the other side: the numbering
is per-universe, and a gate that correctly keeps NetBSD's 164 away from
Ultrix's also keeps Ultrix away from work already done.

7 more are deliberate refusals (the NFS server group, the audit subsystem,
the multiprocessor pair) and 4 would be new work. A number missing there is
not automatically worth doing — but it should be a decided answer rather than
a silent `ENOSYS`, which is how `exportfs` got overlooked until someone asked.

## What is still unimplemented, and why

Seven numbers across all the universes still reach the dispatcher's
default, and they are listed rather than left to be discovered:

| number | call | why not |
|---|---|---|
| 56 | `mpx` | System III multiplexed files — withdrawn before System V, and no corpus here calls it |
| 65 | `mremap` | the 4.2BSD VAX one, superseded before it was used |
| 70 | `sstk` | stack growth by system call; apsim grows the stack itself |
| 71 | `mmap` | the *old* BSD six-argument form. NetBSD's own `mmap` is answered at 197 |
| 94 | `setdopt` | 4.2BSD-era, undocumented in the sources here |
| 465 | `fexecve` | needs exec from a descriptor; apsim's loader takes a path |
| 481 | `wait6` | `wait4` is answered; this wants rusage and siginfo apsim does not track |

Anything not in that list is answered — as an implementation, or as the
deliberate `EPERM` of a privileged call. Re-check with a probe rather than by
grepping for `case`: the indirect syscall (0, and NetBSD's 198) is handled
before the switch, so `case`-counting reports it missing when it is not.

## Gaps

No source on hand for **System V R2**, which apsim has a universe for. Its
numbers in the code rest on the reasoning recorded in `apsim_io.c` beside
`Ksvr2` and in the syscall cases themselves, not on a vendor file that has been
read. (32V, formerly listed here, now has its pre-4.1 numbering from TUHS.) The
`openbsd`, `netbsdaout`, and `netbsd15elf` tables are reference-only — the
universal libc does not build against them and apsim keys those universes on
their personality flag, not a per-number table — so they are carried in
`numbers.tsv` but not yet wired into `MANIFEST.tsv`'s checksummed provenance.

## The thing this table is for

113 of the 470 distinct numbers mean different things in different
universes, across 21 of them. A few that matter:

| number | System III | 4.2/4.3BSD | Ultrix 2.0–4.5 | NetBSD 10 |
|---|---|---|---|---|
| 57 | `utssys` | `symlink` | `symlink` | `symlink` |
| 151 | — | — | `msgctl` | — |
| 158 | — | — | `uname` | `compat_20_fstatfs` |
| 163 | — | — | `getmnt` | `compat_09_osetdomainname` |
| 164 | — | — | `getdirentries` | **`compat_09_ouname`** |
| 169 | — | — | `getdomainname` | `compat_10_osemsys` |
| 170 | — | — | `setdomainname` | `compat_10_omsgsys` |
| 256 | — | — | `getsysinfo` (3.0+) | `_ksem_timedwait` |

164 is the one to look at twice. It is `getdirentries` on Ultrix and
`ouname` on NetBSD — two different calls, neither of them the other, both
plausible for a program to be making. Every Ultrix case in `apsim_syscall.c`
is gated on `Kultrix` for this reason, and the gate is not belt-and-braces.

Adding the rest of the BSD lineage turned that from a principle into a count.
Of the **21 calls apsim answers for Ultrix, sixteen mean something different
somewhere else in this table**:

| number | Ultrix | elsewhere |
|---|---|---|
| 151 | `msgctl` | `sigemu` (Quasijarus) |
| 155 | `semctl` | `nfssvc` |
| 156 | `semget` | **`getdirentries`** (4.4BSD) |
| 157 | `semop` | `statfs` |
| 158 | `uname` | `fstatfs` (Reno onward) |
| 160 | `plock` | `async_daemon` |
| 161 | `lockf` | `getfh` (Reno onward) |
| 162 | `ustat` | `ogetdomainname` |
| 163 | `getmnt` | `osetdomainname` |
| 164 | `getdirentries` | **`ouname`** (NetBSD) |
| 168 | `exportfs` | `__futex_get_robust_list` |
| 169, 170 | `get`/`setdomainname` | `osemsys`, `omsgsys` |
| 171 | `sigpending` | `shmsys` (Reno, Net/2, 4.4) |
| 256, 257 | `get`/`setsysinfo` | `_ksem_timedwait`, `mq_open` |

Note the near-inversion: Ultrix puts `getdirentries` at 164 where NetBSD has
`ouname`, and 4.4BSD puts `getdirentries` at 156 where Ultrix has `semget`.
Answering one of these for the wrong guest would not fail loudly — it would do
a plausible wrong thing with arguments meant for another call. `tests/
ultrixgate.s` is the negative check: under a non-Ultrix universe every one
of them must still come back `ENOSYS`.

BSD's own numbering is uniform across its ports — not one of these headers has
a machine conditional in it. The per-architecture split is DEC's habit, not
UNIX's.

## Two traps, both of which caught this project

**Ultrix 4.x's header describes two machines.** DEC shipped one `syscall.h`
covering the VAX and the MIPS DECstation, and the arms disagree — `uname` is
158 on VAX and 179 on MIPS, `getdirentries` 164 and 159. The blocks sit
adjacent with no release number in sight, so the MIPS set reads convincingly
as a later revision of the VAX one. It is not. Adopting it would put
`setdomainname` on VAX 4.x's `mount`. `collect.py` takes the VAX arm, and
tracks conditional *nesting* to do it: the mips block contains an
`#ifdef notdef`, and a reader that treats the first `#endif` as the end of the
arm quietly collects the MIPS numbers as VAX ones.

The guard is not even spelled the same way twice: 4.0 writes `#ifdef mips`
with `#else vax`, 4.5 writes `#ifdef __mips`. `collect.py` matches either, and
the check that it worked is `uname` — 158 on VAX, 179 on MIPS, so a collector
that has silently taken the wrong arm says 179 and is caught immediately.

The **UWS** tapes (`AQ-D7190-JS_UWS_4.0A`, and 2.3's) are DECwindows: X11
binaries and libraries in `UDW`/`UDT`/`UDX` subsets, carrying no `syscall.h`.
The base OS is the `Supported` tape.

**Ultrix 1.0 and 1.1 are not Ultrix, numerically.** Their `syscall.h` is
byte-identical to 4.2BSD's — one SHA-256 covering all three, 113 numbers,
stopping at 150. There is not even a `uname` binary in `/bin`. Any claim about
"what Ultrix does" needs a release attached to it, and the first two releases
answer "4.2BSD".

The additions then arrive in two steps, not one, which is only visible with 1.2
in hand:

| release | numbers | what it adds |
|---|---|---|
| 1.0, 1.1 | 113 | nothing — Berkeley's `syscall.h 4.13 83/08/11`, verbatim |
| **1.2** | 125 | System V IPC individually at 151–157, `uname` **158**, `shmsys`, `plock`, `lockf`, `ustat` |
| 2.0 | 132 | `getmnt` 163, `getdirentries` 164, the NFS group 165–167, `get`/`setdomainname` 169/170 |
| 2.2 | 133 | `exportfs` 168, and nothing else — the one number between 2.0 and 3.0 |
| 3.0 | 138 | `getsysinfo` 256 |
| 4.0 | 142 | the audit subsystem `audcntl`/`audgen` 252/253 and the multiprocessor pair `startcpu`/`stopcpu` 254/255 |
| 4.5 | 144 | `utc_gettime`/`utc_adjtime` 233/234, and nothing else over 4.0 |

1.2's header is DEC's own — `@(#)syscall.h 1.3 (ULTRIX) 6/28/85` sitting above
the Berkeley line it was derived from, which is the same Berkeley line 1.1
shipped untouched. That is the moment Ultrix's syscall interface stops being
4.2BSD's.

## Querying it

    # what is 164, everywhere?
    awk -F'\t' '$2==164' numbers.tsv

    # everything Ultrix 3.0 added over 4.2BSD (bash: $'\t' is a real tab)
    join -v1 -t$'\t' \
      <(awk -F'\t' '$1=="ultrix-3.0"{print $2"\t"$3}' numbers.tsv | sort) \
      <(awk -F'\t' '$1=="4.2bsd"{print $2}' numbers.tsv | sort)
