# The 4.4BSD and Net/2 personalities

`APSIM_KERNEL=4.4` (also `lite1`, `lite2`, `44`) and `APSIM_KERNEL=net2` (also
`reno`).  Two personalities, because the renumbering that separates 4.3 from
4.4 happened in two steps and there are binaries from between them.

## Tahoe is not one either

4.3BSD-Tahoe's `syscall.h` is **byte-identical** to 4.3's -- same 114 entries,
same sha256.  So are its `struct stat` and its `struct direct`; the only change
in `types.h` is an added `qaddr_t` typedef, which nothing apsim marshals uses.
Tahoe was a machine-independence release, not an ABI one, and `APSIM_KERNEL=4.3`
is exactly right for a Tahoe binary.

## Net/1 is not one of them

Net/1 (1989) is the *networking* release: the socket layer (`uipc_*.c`,
`sys_socket.c`), the resolver, the network headers and the network programs.
It ships no `sys/syscall.h`, no `sysent[]`, and no syscall stubs -- its
`lib/libc` is `inet`, `net` and `ns`, none of which contain a `chmk`.  It was
meant to drop onto a 4.3BSD system, so a Net/1 binary's numbering *is* 4.3's
and `APSIM_KERNEL=4.3` is the right answer for one.  There is nothing to add.

## Reno and Net/2 are one personality

4.3-Reno (1990) is where the low renumbering happened -- sockets already at
27-32, `sigaction` 46, `sigprocmask` 48, `sigpending` 52, `geteuid` 25,
`getegid` 43, `getppid` 39.  Net/2 (1991) is Reno's table less `execv` (11) and
`quota` (149), with 82 respelled from `setpgrp` to `setpgid`; apsim serves 11
and 149 canonically already, so `reno` is an alias rather than a second
personality.

They agree on every shape too, and not merely in the fields that matter:
`struct stat` and `struct direct` are textually identical between the two
trees, and the width typedefs differ only in ordering and comments -- `dev_t`
short, `off_t` long, `u_short d_namlen`, `st_flags`/`st_gen` in 4.2's spares.

## Where the three sit

Net/2 and 4.4 **never disagree about a number they share** -- across all 136 of
Net/2's entries there is not one name mismatch with 4.4.  The difference is
entirely that 4.4 *moved* a set of calls up into 188-204 to carry a quad
`off_t` and a 96-byte `struct stat`, and retired the old numbers:

    call            4.3    Net/2 / Reno    4.4
    lseek            19        19          199  (quad offset)
    stat             38        38          188  (96-byte struct)
    lstat            40        40          190
    fstat            62        62          189
    mmap             71        71 (6 args) 197  (8 args, pad + quad)
    truncate        129       129          200  (quad length)
    ftruncate       130       130          201
    getrlimit       144       144          194
    setrlimit       145       145          195
    getdirentries   156       156          196

So Net/2 is 4.4's low numbering on 4.3's shapes, and that is exactly what the
`net2` personality is: the same remap table as 4.4 for everything below 188,
`Dir42` rather than `Dir44`, `put_guest_stat42` rather than `put_guest_stat44`,
and no quad arguments anywhere.

Net/2 needs four remaps 4.4 does not: `getkerninfo` 63 (Reno's `sysctl`
precursor, which 4.4 replaced outright), `mmap` 71, `getdirentries` 156 -- a
number Ultrix spends on `semget` -- and `async_daemon` 160.  `mmap` routes to
apsim's 197 handler because that body reads `addr`/`len`/`prot`/`flags`/`fd`
and never the offset, so Net/2's six arguments line up with it exactly.

# The 4.4BSD numbering in detail

4.4 renumbered the system call table more heavily than any release since V7,
and the numbers it reused are the problem.  A 4.4 binary run under the 4.3
personality does not fail cleanly: syscall 46 is `sigaction` to the binary and
`setgid` to the kernel, so installing a signal handler quietly changes the
process group id and reports success.

Nothing about the era is inferred at load time -- an a.out header carries no
era, and a wrong guess here is worse than no guess.

## What the three trees define

The tables come from each tree's own `sys/sys/syscall.h`, recorded in
`numbers.tsv` (`4.4bsd`, `4.4lite1`, `4.4lite2`) and cross-checked against
`sys/kern/syscalls.master`, which is also where the argument counts below come
from.

    4.4BSD        137 calls
    4.4BSD-Lite1  137   identical to 4.4BSD, number for number
    4.4BSD-Lite2  141   drops shmsys 171; adds undelete 205 and
                        shmat/shmctl/shmdt/shmget 228-231

So there is one 4.4 numbering, not three, and `lite2` is the only flag that
changes behaviour.

## What changed from 4.3, and why each case is handled the way it is

Three distinct things happened; they need different treatment.

**The sockets moved down into 27-32**, onto numbers the earlier lineage spends
on `alarm`/`fstat`/`pause`/`utime`/`stty`/`gtty`.  NetBSD inherited this
arrangement, so apsim already keeps its canonical socket handlers at the old
compat_43 numbers (99, 113, 114, 125, 141, 150) and both personalities route to
them.

**Calls whose arguments outgrew their shape moved up into 188-204.**  `off_t`
became a quad and `struct stat` grew from 64 bytes to 96, so `stat`/`fstat`/
`lstat` went to 188/189/190 and `lseek`/`truncate`/`ftruncate` to 199/200/201.
The old numbers stay behind with the old shape -- which is why 38 can mean one
thing to a 4.3 binary and another to a 4.4 one, and why apsim marshals by how
the call arrived rather than by which personality is set.

**Numbers 4.3 had retired as "old" came back.**  23 was old `setuid` and is
POSIX `setuid`; 25 was old `stime` and is `geteuid`; 43 was `times` and is
`getegid`; 39 was 4.1's `setpgrp` and is `getppid`.  These are the ones that
would return a plausible wrong answer rather than an error.

Calls whose earlier meaning is unrelated go to synthetic codes (`B44(n)`) so the
two meanings cannot be confused -- `sigaction` 46, `sigprocmask` 48,
`sigpending` 52, `sigaltstack` 53, `sigsuspend` 111, `fchdir` 13, `chflags` 34,
`fchflags` 35, `wait4` 7, `revoke` 56, `msync` 65, `statfs` 157, `fstatfs` 158.

Everything else -- 92 of the 137 -- keeps its 4.3 number and meaning and falls
through unchanged.

## The two layouts that fail silently

Both were measured rather than read off the headers: compiled against 4.4's own
`<sys/stat.h>` and `<sys/mount.h>` with the cross compiler and run under apsim.

`struct stat`, 96 bytes:

    dev 0  ino 4  mode 8  nlink 10  uid 12  gid 16  rdev 20
    atimespec 24  mtimespec 32  ctimespec 40
    size 48 (quad)  blocks 56 (quad)  blksize 64  flags 68  gen 72

`struct statfs`, 256 bytes, `MNAMELEN` 90:

    type 0 (short)  flags 2 (short)  bsize 4  iosize 8
    blocks 12  bfree 16  bavail 20  files 24  ffree 28  fsid 32 (8)
    mntonname 76 (90)  mntfromname 166 (90)

And `struct dirent`: 4.2 spends bytes 6 and 7 on a `u_short d_namlen`, while 4.4
split them into `d_type` then `d_namlen`.  Handing the 4.2 form to a 4.4 reader
on a little-endian VAX yields `d_namlen == 0` for every entry -- an empty
directory, reported successfully.  `Dir44` selects the split.

## Coverage

    4.3BSD           114 of 114   complete
    4.3BSD-Tahoe     114 of 114   complete (it is 4.3)
    4.3BSD-Reno      136 of 138
    BSD Net/2        134 of 136
    4.4BSD / Lite1   131 of 137
    4.4BSD-Lite2     130 of 141

What is left is in every case what the release itself does not implement:

    115 vtrace     syscalls.master: OBSOL
    119 resuba     syscalls.master: UNIMPL nosys
    184 lfs_bmapv  UNIMPL nosys      (4.4 only)
    185 lfs_markv  UNIMPL nosys
    186 lfs_segclean UNIMPL nosys
    187 lfs_segwait  UNIMPL nosys

so ENOSYS from apsim is the same answer the real kernel gives.

### sstk, and two stubs that succeed

`sstk` (70) is the one place where "unimplemented" is itself version-dependent,
and it took reading four kernels to see it.  4.3, Tahoe and Ultrix leave the
kernel function an **empty body** -- it falls off the end, so the call succeeds
and changes nothing.  Reno rewrote it to `return (EOPNOTSUPP)` and Net/2 and 4.4
kept that.  Both do nothing; a caller that checks the return value can tell them
apart, so apsim now answers per era.

`getdopt` (91) and `setdopt` (94) are the same shape of thing: a descriptor-
options interface 4.3 reserved and never wrote, both empty bodies, both
therefore successful.  91 is also the number NetBSD reuses for `getrandom`, so
it stays gated -- but under the BSD lineage it now returns 0 rather than an
error, which is what the empty function does.

Fixing those three is what takes 4.3 and Tahoe from 112/114 to complete.

Lite2 additionally leaves `undelete` 205 (apsim has no whiteout support) and
`shmat`/`shmctl`/`shmdt`/`shmget` 228-231.  Lite1 reaches the same shared memory
through `shmsys` 171, which apsim serves via the SVR2 multiplexed handler; the
Lite2 split would need the arguments repacked into that form and has not been
done.

## Tests

`tests/bsd44.s` -- the renumbering, the 96-byte stat, and
sigaction/sigprocmask/sigpending.  `run.sh` runs it under 4.4, lite1 and lite2,
where it must print `ok`, and under 4.3, netbsd, svr2 and ultrix, where it must
not: the failure mode being guarded against is a wrong success, not an error.

`tests/bsd44dir.s` -- `getdirentries` with the `d_type`/`d_namlen` split, and
`lseek`/`ftruncate` with a quad offset whose high longword is set.  Both are
things that pass by accident if half-implemented; forcing `Dir44` off was
checked to make this test print `bad`.

`tests/net2.s` -- `fstat` on 62 filling the 64-byte struct (`st_size` at 20,
where 4.4 puts `st_rdev`), `getdirentries` on 156 with a `u_short d_namlen`,
`lseek` on 19 with a plain long, and `sigaction`/`sigpending` working.  It must
pass under `net2` and `reno` and fail under BOTH neighbours: under 4.3 because
the signal calls are not there, under 4.4 because 156 is not `getdirentries`.
That two-sided failure is what makes Net/2 a personality rather than an alias
of either.
